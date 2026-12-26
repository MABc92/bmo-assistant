#ifndef BMO_MENU_H
#define BMO_MENU_H

// Меню на кнопках (PCF8574, см. bmo_buttons.h).
//
// Зелёная (коротко) — открыть/закрыть меню. Зелёная (долго, в любом режиме) — выкл/вкл микрофона
// (mute: слово пробуждения и запись не работают, в левом верхнем углу — иконка). Красная — назад.
// Треугольник — OK. Крестовина — курсор; в регуляторах — менять значение (с автоповтором).
//
// Страницы: Громкость, Яркость, Микрофон, Контакты (листать, прозвище, удалить, написать),
// Сообщение (контакт → клавиатура → отправить), Wi-Fi (скан → пароль с клавиатуры → подключить),
// Статус (сеть, IP, память, аптайм, батарея, версия), Настройки (подтверждение отправки Telegram).
// Клавиатура: раскладки рус / англ / 123, Shift, курсор крестовиной, ОК = треугольник.
//
// Простоя BMO_MENU_TIMEOUT_S — меню закрывается само. Пока меню открыто, движок лиц отдыхает
// (BmoAssistant::SetMenuActive), активность кнопками будит экран (NoteButtonActivity).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <cJSON.h>
#include <lvgl.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>

#include <wifi_manager.h>
#include <ssid_manager.h>

#include "board.h"
#include "display.h"
#include "bmo_alarms.h"
#include "bmo_anim_config.h"
#include "bmo_assistant.h"
#include "bmo_buttons.h"
#include "bmo_games.h"
#include "bmo_google.h"
#include "bmo_keys.h"
#include "bmo_lang.h"
#include "bmo_setup_web.h"
#include "bmo_menu_art.h"
#include "bmo_telegram.h"
#include "bmo_tts.h"
#include "bmo_weather.h"

extern "C" const lv_font_t font_bmo_20;
extern "C" const lv_font_t font_bmo_16;

class BmoMenu {
public:
    // Запускает драйвер кнопок и задачу меню (bus — шина I2C кодека)
    static void Start(i2c_master_bus_handle_t bus) {
        BmoButtons::Start(bus);
        xTaskCreate(&BmoMenu::TaskEntry, "bmo_menu", 14336, nullptr, 2, nullptr);
    }

private:
    static constexpr const char* kTag = "BmoMenu";
    static constexpr int kScreenW = 320;
    static constexpr int kScreenH = 240;
    static constexpr unsigned kGreen = 0x6BD4B5;
    static constexpr unsigned kDark = 0x10201A;
    static constexpr int kPadX = 14;      // поля слева и справа: рамка корпуса закрывает ~10 px экрана
    static constexpr int kRowH = 31;      // шаг строк списка (плитка 28 + зазор 3)
    static constexpr int kRows = 5;       // строк на экране списка
    static constexpr int kHomeCount = 5;  // плиток на главном экране
    static constexpr unsigned kTile = 0x56BEA0;        // плитка
    static constexpr unsigned kTileSel = 0xFFF8D6;     // выбранная плитка (кремовая)
    static constexpr unsigned kTileShadow = 0x3C967D;  // тень выбранной плитки
    static constexpr unsigned kTileText = 0x143C30;    // текст на обычной плитке

    // Надпись на языке меню (таблица переводов — bmo_lang.h)
    __attribute__((format_arg(1))) static const char* T(const char* ru) { return BmoLang::Text(ru); }

    // ---- LVGL-хелперы (вызывать только под DisplayLockGuard) ----

    static lv_obj_t* Rect(lv_obj_t* parent, int x, int y, int w, int h, unsigned color, bool opaque = true) {
        lv_obj_t* r = lv_obj_create(parent);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, x, y);
        lv_obj_set_size(r, w, h);
        if (opaque) {
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(r, lv_color_hex(color), 0);
            lv_obj_set_style_radius(r, 3, 0);
        }
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        return r;
    }

    static lv_obj_t* Label(lv_obj_t* parent, const char* text, int x, int y, int w) {
        lv_obj_t* l = lv_label_create(parent);
        lv_obj_set_pos(l, x, y);
        lv_obj_set_width(l, w);
        lv_obj_set_style_text_font(l, &font_bmo_20, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(kDark), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_label_set_text(l, text);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
        return l;
    }

    // Мелкий текст (16 px): подсказки, значения справа, подписи плиток
    static lv_obj_t* SmallLabel(lv_obj_t* parent, const char* text, int x, int y, int w) {
        lv_obj_t* l = Label(parent, text, x, y, w);
        lv_obj_set_style_text_font(l, &font_bmo_16, 0);
        return l;
    }

    // Обрезка UTF-8 строки до max_chars символов с многоточием
    static std::string Shorten(const std::string& text, size_t max_chars) {
        size_t chars = 0, i = 0;
        while (i < text.size()) {
            unsigned char c = (unsigned char)text[i];
            size_t len = c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1));
            if (chars == max_chars) {
                return text.substr(0, i) + "…";
            }
            i += len;
            chars++;
        }
        return text;
    }

    static void SelectStyle(lv_obj_t* label, bool selected) {
        lv_obj_set_style_bg_opa(label, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(label, lv_color_hex(kDark), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(selected ? kGreen : kDark), 0);
        lv_obj_set_style_pad_left(label, selected ? 4 : 0, 0);
        lv_obj_invalidate(label);
    }

    // ---- Интерфейс меню (объекты создаются лениво при первом открытии; статические члены — под классом) ----

    static void EnsureUi() {
        if (root_ != nullptr) {
            return;
        }
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        root_ = Rect(lv_screen_active(), 0, 0, kScreenW, kScreenH, kGreen);
        lv_obj_set_style_radius(root_, 0, 0);
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        // Шапка: маленькое лицо BMO (оживает в меню) и заголовок страницы
        face_ = lv_canvas_create(root_);
        {
            static uint16_t face_px[30 * 24];
            lv_canvas_set_buffer(face_, face_px, 30, 24, LV_COLOR_FORMAT_RGB565);
        }
        lv_obj_set_pos(face_, kPadX, 3);
        lv_obj_remove_flag(face_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(face_, LV_OBJ_FLAG_SCROLLABLE);
        PaintFace(0);
        title_ = Label(root_, "", kPadX + 38, 2, kScreenW - 2 * kPadX - 38);
        lv_label_set_long_mode(title_, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_color(title_, lv_color_hex(kDark), 0);
        content_ = lv_obj_create(root_);
        lv_obj_remove_style_all(content_);
        lv_obj_set_pos(content_, 0, 30);
        lv_obj_set_size(content_, kScreenW, kScreenH - 30);
        lv_obj_remove_flag(content_, LV_OBJ_FLAG_SCROLLABLE);
        // Подсказки внизу в стиле кнопок BMO: жёлтая крестовина, синий треугольник, красный кружок
        cross_group_ = MakeHint(0, kPadX - 2, &cross_hint_);
        ok_group_ = MakeHint(1, 112, &ok_hint_);
        back_group_ = MakeHint(2, 210, &back_hint_);
        // Иконка mute: белый кружок, чёрный микрофон, красная X. На верхнем слое LVGL —
        // видна всегда, поверх лица и поверх меню.
        icon_root_ = Rect(lv_layer_top(), 4, 4, 34, 34, 0xFFFFFF);
        lv_obj_set_style_radius(icon_root_, LV_RADIUS_CIRCLE, 0);
        Rect(icon_root_, 11, 6, 12, 16, kDark);            // корпус микрофона
        Rect(icon_root_, 15, 22, 4, 4, kDark);             // ножка
        Rect(icon_root_, 10, 27, 14, 3, kDark);            // подставка
        lv_obj_t* cross = Label(icon_root_, "X", 0, 3, 34);
        lv_obj_set_style_text_align(cross, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(cross, lv_color_hex(0xC62828), 0);
        lv_obj_add_flag(icon_root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(icon_root_);
    }

    // Подсказки внизу: синий треугольник (= кнопка-треугольник, OK) и красный кружок (= красная
    // кнопка, назад) со словом — что кнопка сделает на этой странице. "" или nullptr — скрыть.
    static void SetHint(const char* ok_text, const char* back_text) {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        SetHintLocked(ok_text, back_text);
    }

    // То же без захвата блокировки дисплея (вызывать из мест, которые уже держат её)
    static void SetHintLocked(const char* ok_text, const char* back_text) {
        SetCrossLocked(nullptr);  // крестовина показывается только там, где она нужна (списки, регуляторы)
        if (ok_text != nullptr && ok_text[0] != '\0') {
            lv_label_set_text(ok_hint_, ok_text);
            lv_obj_remove_flag(ok_group_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ok_group_, LV_OBJ_FLAG_HIDDEN);
        }
        if (back_text != nullptr && back_text[0] != '\0') {
            lv_label_set_text(back_hint_, back_text);
            lv_obj_remove_flag(back_group_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(back_group_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    static void SetCrossLocked(const char* text) {
        if (cross_group_ == nullptr || cross_hint_ == nullptr) {
            return;
        }
        if (text != nullptr && text[0] != '\0') {
            lv_label_set_text(cross_hint_, text);
            lv_obj_remove_flag(cross_group_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(cross_group_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    static void SetCross(const char* text) {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        SetCrossLocked(text);
    }

    static bool PlusShape(int x, int y) {
        return (x >= 6 && x <= 11 && y >= 1 && y <= 16) || (y >= 6 && y <= 11 && x >= 1 && x <= 16);
    }

    // Подсказка: kind 0 — жёлтая крестовина, 1 — синий треугольник, 2 — красный кружок + слово
    static lv_obj_t* MakeHint(int kind, int x, lv_obj_t** label_out) {
        static uint16_t px_cross[18 * 18], px_tri[20 * 18], px_circle[16 * 16];
        lv_obj_t* g = lv_obj_create(root_);
        lv_obj_remove_style_all(g);
        lv_obj_set_pos(g, x, kScreenH - 27);
        lv_obj_set_size(g, 100, 22);
        lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE);
        const int w = kind == 0 ? 18 : (kind == 1 ? 20 : 16);
        const int h = kind == 2 ? 16 : 18;
        uint16_t* buf = kind == 0 ? px_cross : (kind == 1 ? px_tri : px_circle);
        lv_obj_t* c = lv_canvas_create(g);
        lv_canvas_set_buffer(c, buf, w, h, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(c, 0, 2 + (18 - h) / 2);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        const lv_color_t bg = lv_color_hex(kGreen);
        const lv_color_t dark = lv_color_hex(kDark);
        const lv_color_t yellow = lv_color_hex(0xF0C828);
        const lv_color_t blue = lv_color_hex(0x1E88E5);
        const lv_color_t red = lv_color_hex(0xE53935);
        for (int yy = 0; yy < h; yy++) {
            for (int xx = 0; xx < w; xx++) {
                lv_color_t col = bg;
                if (kind == 0) {
                    if (PlusShape(xx, yy)) {
                        col = yellow;
                    } else if (PlusShape(xx - 1, yy) || PlusShape(xx + 1, yy) || PlusShape(xx, yy - 1) ||
                               PlusShape(xx, yy + 1)) {
                        col = dark;
                    }
                } else if (kind == 1) {
                    int half = (yy * 10) / 18;
                    if (xx >= 10 - half && xx <= 10 + half) {
                        col = blue;
                    }
                } else {
                    int dx = xx - 7, dy = yy - 7;
                    if (dx * dx + dy * dy <= 48) {
                        col = red;
                    }
                }
                lv_canvas_set_px(c, xx, yy, col, LV_OPA_COVER);
            }
        }
        *label_out = SmallLabel(g, "", w + 5, 0, 100 - w - 5);
        lv_label_set_long_mode(*label_out, LV_LABEL_LONG_CLIP);
        return g;
    }

    // ---- Лицо BMO в шапке: моргает, радуется при выборе ----

    static void PaintFace(int frame) {
        if (face_ == nullptr) {
            return;
        }
        face_frame_ = frame;
        const lv_color_t bg = lv_color_hex(kGreen);
        const lv_color_t body = lv_color_hex(0x1E3C30);
        const lv_color_t ink = lv_color_hex(0xF0FFF5);
        for (int y = 0; y < 24; y++) {
            for (int x = 0; x < 30; x++) {
                int dx0 = std::max(std::max(5 - x, x - 24), 0), dy0 = std::max(std::max(5 - y, y - 18), 0);
                bool inside = dx0 * dx0 + dy0 * dy0 <= 25;
                lv_color_t col = inside ? body : bg;
                if (inside) {
                    bool on = false;
                    for (int e = 0; e < 2 && !on; e++) {
                        int cx = e == 0 ? 9 : 21, ex = x - cx;
                        if (frame == 0) {
                            on = ex * ex * 9 + (y - 9) * (y - 9) * 4 <= 36;       // открытый глаз
                        } else if (frame == 1) {
                            on = (y == 9 || y == 10) && ex >= -3 && ex <= 3;      // моргнул
                        } else {
                            int ay = 7 + (ex < 0 ? -ex : ex);                     // радостный «^»
                            on = ex >= -3 && ex <= 3 && (y == ay || y == ay + 1);
                        }
                    }
                    int mx = x - 15;
                    if (frame == 2) {
                        on = on || (y >= 15 && mx * mx * 25 + (y - 15) * (y - 15) * 36 <= 900);  // открытая улыбка
                    } else if (mx >= -6 && mx <= 6) {
                        int yc = 15 + (36 - mx * mx) / 12;                       // улыбка
                        on = on || y == yc || y == yc + 1;
                    }
                    if (on) {
                        col = ink;
                    }
                }
                lv_canvas_set_px(face_, x, y, col, LV_OPA_COVER);
            }
        }
        lv_obj_invalidate(face_);
    }

    static void FaceHappy() {
        face_happy_until_us_ = esp_timer_get_time() + 700000;
    }

    // Вызывается из ожидания кнопок: меняет кадр лица, только если он поменялся
    static void FaceTick() {
        if (!face_active_ || face_ == nullptr) {
            return;
        }
        int64_t now = esp_timer_get_time();
        int want = 0;
        if (now < face_happy_until_us_) {
            want = 2;
        } else if ((now / 1000) % 3800 < 140) {
            want = 1;
        }
        if (want != face_frame_) {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            PaintFace(want);
        }
    }

    static void ShowRoot(const char* title, const char* ok, const char* back) {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        ClearContent();
        lv_label_set_text(title_, title);
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(root_);
        lv_obj_move_foreground(icon_root_);
        SetHintLocked(ok, back);
    }

    static void HideRoot() {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }

    static void ClearContent() {
        lv_obj_clean(content_);
    }

    // ---- События кнопок ----

    static bool WaitEvent(BmoButtonEvent& ev, int timeout_ms) {
        // BmoButtons::TakeEvent без таймаута: ждём через vTaskDelay порциями
        TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
        while (true) {
            if (BmoButtons::TakeEvent(ev)) {
                return true;
            }
            if ((long)(xTaskGetTickCount() - deadline) >= 0) {
                return false;
            }
            FaceTick();
            vTaskDelay(pdMS_TO_TICKS(25));
        }
    }

    // Ждёт событие внутри страницы. Глобальное «зелёная долго» (mute) обрабатывает сам.
    // false — таймаут простоя: пора закрывать меню.
    static bool PageEvent(BmoButtonEvent& ev) {
        while (true) {
            if (!WaitEvent(ev, BMO_MENU_TIMEOUT_S * 1000)) {
                return false;
            }
            BmoAssistant::Instance().NoteButtonActivity();
            if (ev.type == BMO_EVT_RELEASE) {
                continue;
            }
            if (ev.button == BMO_BTN_MENU) {
                if (ev.type == BMO_EVT_LONG) {
                    ToggleMute();
                }
                continue;  // короткая зелёная внутри меню — ничего
            }
            return true;
        }
    }

    static bool IsOk(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_OK && ev.type == BMO_EVT_PRESS;
    }

    static bool IsBack(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_BACK && ev.type == BMO_EVT_PRESS;
    }

    static bool IsLeft(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_LEFT && (ev.type == BMO_EVT_PRESS || ev.type == BMO_EVT_REPEAT);
    }

    static bool IsRight(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_RIGHT && (ev.type == BMO_EVT_PRESS || ev.type == BMO_EVT_REPEAT);
    }

    static bool IsUp(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_UP && (ev.type == BMO_EVT_PRESS || ev.type == BMO_EVT_REPEAT);
    }

    static bool IsDown(const BmoButtonEvent& ev) {
        return ev.button == BMO_BTN_DOWN && (ev.type == BMO_EVT_PRESS || ev.type == BMO_EVT_REPEAT);
    }

    static void KeyBeep() {
        BmoTts::Beep(1, 2000, 40, 0);
    }

    static void ToggleMute() {
        bool muted = BmoAssistant::Instance().ToggleMicMuted();
        BmoTts::Beep(1, muted ? 500 : 1000, 100, 0);
        UpdateMicIcon();
    }

    static void UpdateMicIcon() {
        bool want = BmoAssistant::Instance().IsMicMuted();
        if (want && icon_root_ == nullptr) {
            EnsureUi();  // иконка нужна сразу, даже если меню ещё не открывали
        }
        if (icon_root_ == nullptr || want == icon_shown_) {
            return;
        }
        icon_shown_ = want;
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        if (want) {
            lv_obj_remove_flag(icon_root_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(icon_root_);
        } else {
            lv_obj_add_flag(icon_root_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // ---- Списки ----

    // Рисует список строк с курсором sel (top — первая видимая строка)
    static void RenderList(const std::vector<std::string>& items, int sel, int top) {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        ClearContent();
        const int tile_w = kScreenW - 2 * kPadX - 8;
        const int row_h = kRowH - 3;
        const int ty = (row_h - lv_font_get_line_height(&font_bmo_20)) / 2;
        const int vy = (row_h - lv_font_get_line_height(&font_bmo_16)) / 2;
        const int value_w = 120;
        for (int i = 0; i < kRows && top + i < (int)items.size(); i++) {
            // «Название<TAB>значение» — значение рисуется справа мелким шрифтом
            std::string name = items[top + i], value;
            size_t tab = name.find('\t');
            if (tab != std::string::npos) {
                value = name.substr(tab + 1);
                name = name.substr(0, tab);
            }
            bool selected = top + i == sel;
            lv_obj_t* row = Rect(content_, kPadX, i * kRowH, tile_w, row_h, selected ? kTileSel : kTile);
            lv_obj_set_style_radius(row, 9, 0);
            int bd = 0;
            if (selected) {
                bd = 3;
                lv_obj_set_style_border_width(row, bd, 0);
                lv_obj_set_style_border_color(row, lv_color_hex(kDark), 0);
                lv_obj_set_style_border_opa(row, LV_OPA_COVER, 0);
            }
            const unsigned text_color = selected ? kDark : kTileText;
            int name_w = value.empty() ? tile_w - 20 : tile_w - 20 - value_w;
            lv_obj_t* l = Label(row, name.c_str(), 10 - bd, ty - bd, name_w);
            lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_color(l, lv_color_hex(text_color), 0);
            if (!value.empty()) {
                lv_obj_t* v = SmallLabel(row, value.c_str(), tile_w - 10 - value_w - bd, vy - bd, value_w);
                lv_label_set_long_mode(v, LV_LABEL_LONG_CLIP);
                lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
                lv_obj_set_style_text_color(v, lv_color_hex(text_color), 0);
            }
        }
        // Полоска прокрутки справа, если пунктов больше, чем влезает
        int total = (int)items.size();
        if (total > kRows) {
            int track = kRows * kRowH - 3;
            int thumb = std::max(14, track * kRows / total);
            int y = (track - thumb) * top / (total - kRows);
            Rect(content_, kScreenW - kPadX + 2, y, 4, thumb, kDark);
        }
    }

    // Универсальный цикл списка: крестовина двигает курсор, ОК возвращает выбранный индекс,
    // назад — -1, таймаут — -2
    static int ListLoop(const std::vector<std::string>& items, int start = 0) {
        int sel = start;
        int top = 0;
        if (sel >= kRows) {
            top = sel - kRows + 1;
        }
        SetCross(T("выбор"));
        RenderList(items, sel, top);
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -2;
            }
            if (IsUp(ev)) {
                sel = sel > 0 ? sel - 1 : (int)items.size() - 1;
                KeyBeep();
            } else if (IsDown(ev)) {
                sel = sel + 1 < (int)items.size() ? sel + 1 : 0;
                KeyBeep();
            } else if (IsBack(ev)) {
                return -1;
            } else if (IsOk(ev)) {
                KeyBeep();
                return sel;
            } else {
                continue;
            }
            if (sel < top) {
                top = sel;
            }
            if (sel >= top + kRows) {
                top = sel - kRows + 1;
            }
            RenderList(items, sel, top);
        }
    }

    // Страница «текст, ждём ОК/назад»: -1 назад/таймаут
    static int TextPage(const char* title, const std::string& body, const char* ok, const char* back) {
        ShowRoot(title, ok, back);
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            Label(content_, body.c_str(), kPadX, 0, kScreenW - 2 * kPadX);
        }
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -1;
            }
            if (IsOk(ev) || IsBack(ev)) {
                KeyBeep();
                return IsOk(ev) ? 1 : -1;
            }
        }
    }

    // Страница «текст без ожидания» (сканирование, подключение, отправка) — просто показать
    static void InfoPage(const char* title, const std::string& body) {
        ShowRoot(title, nullptr, nullptr);
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        ClearContent();
        Label(content_, body.c_str(), kPadX, 0, kScreenW - 2 * kPadX);
    }

    // ---- Регулятор с полоской из 10 сегментов (громкость, яркость) ----

    static void RenderBar(const char* title, int value, int max) {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        ClearContent();
        lv_label_set_text(title_, title);
        SetCrossLocked(T("менять"));
        int filled = max <= 0 ? 0 : (value * 10 + max / 2) / max;
        const int cw = 24, ch = 34, gap = 4;
        int x0 = (kScreenW - (10 * cw + 9 * gap)) / 2;
        for (int i = 0; i < 10; i++) {
            lv_obj_t* cell = Rect(content_, x0 + i * (cw + gap), 60, cw, ch, kDark, i < filled);
            if (i >= filled) {
                lv_obj_set_style_border_width(cell, 2, 0);
                lv_obj_set_style_border_color(cell, lv_color_hex(kDark), 0);
                lv_obj_set_style_border_opa(cell, LV_OPA_COVER, 0);
            }
        }
        char num[16];
        snprintf(num, sizeof(num), "%d", value);
        lv_obj_t* l = Label(content_, num, 0, 120, kScreenW);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }

    // ---- Клавиатура ----

    struct KeyDef {
        const char* lo;    // надпись без Shift
        const char* up;    // надпись со Shift (буквы)
        const char* value; // что вставляется (UTF-8); у служебных nullptr
        float units;       // ширина в условных единицах
        uint8_t code;      // 0 символ, 1 Shift, 2 раскладка, 3 стереть, 4 готово, 5 пробел
    };

    static const std::vector<std::vector<std::vector<KeyDef>>>* Layouts() {
        static const std::vector<std::vector<std::vector<KeyDef>>> layouts = {
            // рус
            {{{"й","Й","й",1,0},{"ц","Ц","ц",1,0},{"у","У","у",1,0},{"к","К","к",1,0},{"е","Е","е",1,0},
              {"н","Н","н",1,0},{"г","Г","г",1,0},{"ш","Ш","ш",1,0},{"щ","Щ","щ",1,0},{"з","З","з",1,0},
              {"х","Х","х",1,0},{"ъ","Ъ","ъ",1,0}},
             {{"ф","Ф","ф",1,0},{"ы","Ы","ы",1,0},{"в","В","в",1,0},{"а","А","а",1,0},{"п","П","п",1,0},
              {"р","Р","р",1,0},{"о","О","о",1,0},{"л","Л","л",1,0},{"д","Д","д",1,0},{"ж","Ж","ж",1,0},
              {"э","Э","э",1,0}},
             {{"я","Я","я",1,0},{"ч","Ч","ч",1,0},{"с","С","с",1,0},{"м","М","м",1,0},{"и","И","и",1,0},
              {"т","Т","т",1,0},{"ь","Ь","ь",1,0},{"б","Б","б",1,0},{"ю","Ю","ю",1,0},{"ё","Ё","ё",1,0}},
             {{"Shift","Shift",nullptr,2,1},{"РУС","РУС",nullptr,1.5f,2},{"пробел","пробел"," ",4,5},
              {"<","<",nullptr,1.5f,3},{"ОК","ОК",nullptr,2,4}}},
            // англ
            {{{"q","Q","q",1,0},{"w","W","w",1,0},{"e","E","e",1,0},{"r","R","r",1,0},{"t","T","t",1,0},
              {"y","Y","y",1,0},{"u","U","u",1,0},{"i","I","i",1,0},{"o","O","o",1,0},{"p","P","p",1,0}},
             {{"a","A","a",1,0},{"s","S","s",1,0},{"d","D","d",1,0},{"f","F","f",1,0},{"g","G","g",1,0},
              {"h","H","h",1,0},{"j","J","j",1,0},{"k","K","k",1,0},{"l","L","l",1,0}},
             {{"z","Z","z",1,0},{"x","X","x",1,0},{"c","C","c",1,0},{"v","V","v",1,0},{"b","B","b",1,0},
              {"n","N","n",1,0},{"m","M","m",1,0}},
             {{"Shift","Shift",nullptr,2,1},{"ENG","ENG",nullptr,1.5f,2},{"пробел","пробел"," ",4,5},
              {"<","<",nullptr,1.5f,3},{"ОК","ОК",nullptr,2,4}}},
            // 123
            {{{"1","1","1",1,0},{"2","2","2",1,0},{"3","3","3",1,0},{"4","4","4",1,0},{"5","5","5",1,0},
              {"6","6","6",1,0},{"7","7","7",1,0},{"8","8","8",1,0},{"9","9","9",1,0},{"0","0","0",1,0}},
             {{"-","-","-",1,0},{"_","_","_",1,0},{"@","@","@",1,0},{"#","#","#",1,0},{"$","$","$",1,0},
              {"%","%","%",1,0},{"&","&","&",1,0},{"*","*","*",1,0},{"(","(", "(",1,0},{")",")",")",1,0}},
             {{"+","+","+",1,0},{"=","=","=",1,0},{"?","?","?",1,0},{"!","!","!",1,0},{".",".",".",1,0},
              {",",",",",",1,0},{":",":",":",1,0},{";",";",";",1,0},{"/","/","/",1,0}},
             {{"123","123",nullptr,1.5f,2},{"пробел","пробел"," ",5,5},{"<","<",nullptr,1.5f,3},
              {"ОК","ОК",nullptr,2,4}}},
        };
        return &layouts;
    }

    struct KeyBox {
        const KeyDef* def = nullptr;
        lv_obj_t* box = nullptr;
        lv_obj_t* label = nullptr;
    };

    struct KeyboardResult {
        bool ok = false;
        std::string text;
    };

    // Строка ввода: одна строка, показываем последние 23 символа (UTF-8 считаем символами, не байтами)
    static std::string TruncateForShow(const std::string& text) {
        size_t chars = 0;
        for (unsigned char c : text) {
            if ((c & 0xC0) != 0x80) {
                chars++;
            }
        }
        if (chars <= 24) {
            return text + "_";
        }
        size_t skip = chars - 23, from = 0, seen = 0;
        while (from < text.size()) {
            if (((unsigned char)text[from] & 0xC0) != 0x80) {
                if (seen == skip) {
                    break;
                }
                seen++;
            }
            from++;
        }
        return "…" + text.substr(from) + "_";
    }

    // Экранная клавиатура: крестовина — курсор, треугольник — нажать клавишу, красная — отмена.
    // initial — начальный текст (например, сохранённый пароль), start_layout — 0 рус, 1 англ, 2 цифры.
    static KeyboardResult Keyboard(const char* title, const std::string& initial, int start_layout) {
        std::string text = initial;
        bool shift = false;
        int layout = start_layout;
        int cur_row = 0, cur_col = 0;
        std::vector<std::vector<KeyBox>> grid;

        auto render = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_label_set_text(title_, title);
            SetHintLocked(T("ввод"), T("отмена"));
            input_label_ = Label(content_, TruncateForShow(text).c_str(), kPadX, 0, kScreenW - 2 * kPadX);
            lv_label_set_long_mode(input_label_, LV_LABEL_LONG_CLIP);  // одна строка, на клавиши не налезает
            const auto& rows = (*Layouts())[layout];
            const int kh = 32, vgap = 4, y0 = 34;  // 4 ряда: 34..174, подсказки ниже
            grid.clear();
            grid.resize(rows.size());
            for (size_t r = 0; r < rows.size(); r++) {
                float total = 0;
                for (auto& k : rows[r]) {
                    total += k.units;
                }
                int x = 12;
                const int row_w = kScreenW - 28;
                int gap = 2;
                int free_w = row_w - gap * ((int)rows[r].size() - 1);
                for (size_t c = 0; c < rows[r].size(); c++) {
                    int w = (int)(free_w * rows[r][c].units / total);
                    lv_obj_t* box = Rect(content_, x, y0 + r * (kh + vgap), w, kh, 0xFFFFFF);
                    lv_obj_t* lab = Label(box, T(shift && rows[r][c].up != nullptr ? rows[r][c].up : rows[r][c].lo),
                                          0, 7, w);
                    lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
                    lv_obj_set_align(lab, LV_ALIGN_CENTER);
                    grid[r].push_back({&rows[r][c], box, lab});
                    x += w + gap;
                }
            }
            cur_row = cur_row < (int)rows.size() ? cur_row : (int)rows.size() - 1;
            cur_col = cur_col < (int)rows[cur_row].size() ? cur_col : (int)rows[cur_row].size() - 1;
            PaintCursor(grid, -1, -1, cur_row, cur_col);
        };

        render();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return {false, ""};
            }
            const auto& rows = (*Layouts())[layout];
            if (IsUp(ev)) {
                cur_row = cur_row > 0 ? cur_row - 1 : (int)rows.size() - 1;
            } else if (IsDown(ev)) {
                cur_row = cur_row + 1 < (int)rows.size() ? cur_row + 1 : 0;
            } else if (IsLeft(ev)) {
                cur_col = cur_col > 0 ? cur_col - 1 : (int)rows[cur_row].size() - 1;
            } else if (IsRight(ev)) {
                cur_col = cur_col + 1 < (int)rows[cur_row].size() ? cur_col + 1 : 0;
            } else if (IsBack(ev)) {
                KeyBeep();
                return {false, ""};
            } else if (IsOk(ev)) {
                const KeyDef& k = *grid[cur_row][cur_col].def;
                if (k.code == 4) {  // готово
                    KeyBeep();
                    return {true, text};
                }
                if (k.code == 3) {  // стереть последний UTF-8 символ
                    while (!text.empty() && ((unsigned char)text.back() & 0xC0) == 0x80) {
                        text.pop_back();
                    }
                    if (!text.empty()) {
                        text.pop_back();
                    }
                } else if (k.code == 1) {  // Shift
                    shift = !shift;
                    auto display = Board::GetInstance().GetDisplay();
                    DisplayLockGuard lock(display);
                    for (auto& row : grid) {
                        for (auto& kb : row) {
                            if (kb.def->up != nullptr) {
                                lv_label_set_text(kb.label, T(shift ? kb.def->up : kb.def->lo));
                            }
                        }
                    }
                    KeyBeep();
                    continue;
                } else if (k.code == 2) {  // раскладка по кругу
                    layout = (layout + 1) % 3;
                    cur_col = 0;
                    render();
                    KeyBeep();
                    continue;
                } else if (k.value != nullptr && text.size() < 140) {
                    text += k.value;
                }
                KeyBeep();
                auto display = Board::GetInstance().GetDisplay();
                DisplayLockGuard lock(display);
                lv_label_set_text(input_label_, TruncateForShow(text).c_str());
                continue;
            } else {
                continue;
            }
            cur_col = cur_col < (int)rows[cur_row].size() ? cur_col : (int)rows[cur_row].size() - 1;
            {
                auto display = Board::GetInstance().GetDisplay();
                DisplayLockGuard lock(display);
                PaintCursor(grid, saved_row_, saved_col_, cur_row, cur_col);
            }
            KeyBeep();
        }
    }

    // Снимает подсветку со старой клавиши и ставит на новую
    static void PaintCursor(std::vector<std::vector<KeyBox>>& grid, int old_r, int old_c, int new_r, int new_c) {
        if (old_r >= 0 && old_r < (int)grid.size() && old_c >= 0 && old_c < (int)grid[old_r].size()) {
            restyle(grid[old_r][old_c], false);
        }
        if (new_r >= 0 && new_r < (int)grid.size() && new_c >= 0 && new_c < (int)grid[new_r].size()) {
            restyle(grid[new_r][new_c], true);
        }
        saved_row_ = new_r;
        saved_col_ = new_c;
    }

    static void restyle(KeyBox& kb, bool cursor) {
        lv_obj_set_style_bg_color(kb.box, lv_color_hex(cursor ? kDark : 0xFFFFFF), 0);
        lv_obj_set_style_text_color(kb.label, lv_color_hex(cursor ? kGreen : kDark), 0);
        lv_obj_invalidate(kb.box);
    }

    // ---- Wi-Fi ----

    struct Ap {
        std::string ssid;
        int rssi = 0;
        int channel = 0;
        wifi_auth_mode_t auth = WIFI_AUTH_OPEN;
    };

    // Сканируем как штатный портал настройки (esp-wifi-connect): неблокирующий старт
    // + ждём событие WIFI_EVENT_SCAN_DONE. Блокирующий вариант возвращал 0 записей.
    static void ScanEventHandler(void* arg, esp_event_base_t base, int32_t id, void* data) {
        if (scan_events_ != nullptr) {
            xEventGroupSetBits(scan_events_, BIT0);
        }
    }

    static bool ScanAps(std::vector<Ap>& out) {
        if (scan_events_ == nullptr) {
            scan_events_ = xEventGroupCreate();
            esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, &ScanEventHandler, nullptr);
        }
        wifi_scan_config_t cfg = {};
        cfg.show_hidden = false;
        cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;  // активно спрашиваем точки: видит больше сетей
        cfg.scan_time.active.min = 120;
        cfg.scan_time.active.max = 300;
        cfg.scan_time.passive = 360;
        xEventGroupClearBits(scan_events_, BIT0);
        esp_err_t err = esp_wifi_scan_start(&cfg, false);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "Wi-Fi scan start failed: %s", esp_err_to_name(err));
            return false;
        }
        if (xEventGroupWaitBits(scan_events_, BIT0, pdTRUE, pdFALSE, pdMS_TO_TICKS(10000)) == 0) {
            ESP_LOGE(kTag, "Wi-Fi scan did not finish in 10 s");
            esp_wifi_scan_stop();
            return false;
        }
        uint16_t n = 0;
        esp_wifi_scan_get_ap_num(&n);
        ESP_LOGI(kTag, "Wi-Fi scan done, %d records", (int)n);
        if (n == 0) {
            return true;
        }
        std::vector<wifi_ap_record_t> recs(n);
        if (esp_wifi_scan_get_ap_records(&n, recs.data()) != ESP_OK) {
            return false;
        }
        out.clear();
        for (uint16_t i = 0; i < n; i++) {
            if (recs[i].ssid[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (auto& a : out) {
                if (a.ssid == (const char*)recs[i].ssid) {
                    dup = true;
                    if (recs[i].rssi > a.rssi) {
                        a.rssi = recs[i].rssi;
                        a.channel = recs[i].primary;
                        a.auth = recs[i].authmode;
                    }
                    break;
                }
            }
            if (!dup) {
                out.push_back({(const char*)recs[i].ssid, recs[i].rssi, recs[i].primary, recs[i].authmode});
            }
        }
        std::sort(out.begin(), out.end(), [](const Ap& a, const Ap& b) { return a.rssi > b.rssi; });
        if (out.size() > 24) {
            out.resize(24);
        }
        return true;
    }

    static std::string SavedPassword(const std::string& ssid) {
        for (auto& item : SsidManager::GetInstance().GetSsidList()) {
            if (item.ssid == ssid) {
                return item.password;
            }
        }
        return "";
    }

    // Меню Wi-Fi: скан → выбор → пароль → подключение.
    // Важно: обработчик SCAN_DONE станции (WifiStation) на ЛЮБОЕ сканирование вызывает
    // esp_wifi_scan_get_ap_records и съедает результаты — поэтому сканируем только когда
    // станция остановлена (её обработчики сняты, Wi-Fi выключен), драйвер поднимаем сами.
    static bool WifiConnectFlow() {
        auto& wifi = WifiManager::GetInstance();
        if (!wifi.IsInitialized() || wifi.IsConfigMode()) {
            TextPage("Wi-Fi", T("Wi-Fi сейчас занят режимом настройки.\nСначала закончите настройку через портал."),
                     nullptr, T("назад"));
            return false;
        }
        bool picked = false;
        std::string picked_ssid, picked_pass;
        int picked_channel = 0;

        wifi.StopStation();
        esp_wifi_set_mode(WIFI_MODE_STA);
        esp_wifi_start();
        while (true) {
            InfoPage("Wi-Fi", T("Сканирование… подождите"));
            std::vector<Ap> aps;
            if (!ScanAps(aps)) {
                // одна автоматическая повторная попытка через секунду
                vTaskDelay(pdMS_TO_TICKS(1000));
                ScanAps(aps);
            }
            if (aps.empty()) {
                if (TextPage("Wi-Fi", T("Сетей не нашла.\nПопробовать ещё раз?"), T("повторить"), T("назад")) == 1) {
                    continue;
                }
                break;  // назад — просто вернёмся к прежней сети
            }
            std::vector<std::string> rows;
            for (auto& a : aps) {
                char line[64];
                snprintf(line, sizeof(line), "%s  %d", a.ssid.c_str(), a.rssi);
                rows.push_back(line);
            }
            ShowRoot(T("Wi-Fi: выбери сеть"), T("выбрать"), T("назад"));
            int sel = ListLoop(rows);
            if (sel < 0) {
                break;
            }
            const Ap& ap = aps[sel];
            std::string pass;
            if (ap.auth != WIFI_AUTH_OPEN) {
                std::string title = T("Пароль: ") + ap.ssid;
                KeyboardResult kr = Keyboard(title.c_str(), SavedPassword(ap.ssid), 1);
                if (!kr.ok) {
                    continue;
                }
                pass = kr.text;
            }
            picked = true;
            picked_ssid = ap.ssid;
            picked_pass = pass;
            picked_channel = ap.channel;
            break;
        }

        if (picked) {
            // Сохраняем сеть первой в списке (она становится основной)
            auto& sm = SsidManager::GetInstance();
            sm.AddSsid(picked_ssid, picked_pass, (uint8_t)picked_channel);
            for (int i = 0; i < (int)sm.GetSsidList().size(); i++) {
                if (sm.GetSsidList()[i].ssid == picked_ssid) {
                    sm.SetDefaultSsid(i);
                    break;
                }
            }
            ESP_LOGI(kTag, "Wi-Fi: connecting to %s", picked_ssid.c_str());
        }
        esp_wifi_stop();  // иначе station->Start() упадёт на повторном esp_wifi_start
        wifi.StartStation();
        InfoPage("Wi-Fi", T("Подключение… подождите"));
        bool ok = false;
        for (int i = 0; i < 40 && !ok; i++) {
            ok = wifi.IsConnected();
            if (!ok) {
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        }
        if (ok) {
            std::string msg = T("Подключено:\n") + wifi.GetSsid() + "\n" + wifi.GetIpAddress();
            TextPage("Wi-Fi", msg, T("назад"), T("назад"));
            return true;
        }
        TextPage("Wi-Fi", T("Не удалось подключиться.\nПроверь пароль; плата продолжит\nпробовать сама."),
                 nullptr, T("назад"));
        return false;
    }

    // ---- Страницы верхнего уровня ----

    static void VolumePage() {
        auto* codec = Board::GetInstance().GetAudioCodec();
        int level = (codec->output_volume() + 5) / 10;
        RenderBar(T("Громкость"), level, 10);
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return;
            }
            int next = level;
            if (IsLeft(ev)) {
                next = level - 1;
            } else if (IsRight(ev)) {
                next = level + 1;
            } else if (IsOk(ev) || IsBack(ev)) {
                KeyBeep();
                return;
            } else {
                continue;
            }
            next = next < 0 ? 0 : (next > 10 ? 10 : next);
            if (next != level) {
                level = next;
                codec->SetOutputVolume(level * 10);
                BmoTts::Beep(1, 1000, 60, 0);
                RenderBar(T("Громкость"), level, 10);
            }
        }
    }

    static void BrightnessPage() {
        auto* backlight = Board::GetInstance().GetBacklight();
        int pct = backlight != nullptr ? backlight->brightness() : 100;
        pct = (pct / 10) * 10;
        if (pct < 10) {
            pct = 10;
        }
        RenderBar(T("Яркость"), pct, 100);
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                BmoAssistant::Instance().SetBrightnessPercent(pct);
                return;
            }
            int next = pct;
            if (IsLeft(ev)) {
                next = pct - 10;
            } else if (IsRight(ev)) {
                next = pct + 10;
            } else if (IsOk(ev) || IsBack(ev)) {
                KeyBeep();
                BmoAssistant::Instance().SetBrightnessPercent(pct);
                return;
            } else {
                continue;
            }
            next = next < 10 ? 10 : (next > 100 ? 100 : next);
            if (next != pct) {
                pct = next;
                BmoAssistant::Instance().SetBrightnessPercent(pct);
                BmoTts::Beep(1, 1400, 40, 0);
                RenderBar(T("Яркость"), pct, 100);
            }
        }
    }

    static void MicPage() {
        auto render = []() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_label_set_text(title_, T("Микрофон"));
            SetHintLocked(nullptr, T("назад"));
            bool muted = BmoAssistant::Instance().IsMicMuted();
            lv_obj_t* l = Label(content_, muted ? T("ВЫКЛ") : T("ВКЛ"), 0, 70, kScreenW);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(l, lv_color_hex(muted ? 0xC62828 : kDark), 0);
        };
        render();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return;
            }
            if (IsLeft(ev) || IsRight(ev) || IsOk(ev)) {
                ToggleMute();
                render();
            } else if (IsBack(ev)) {
                KeyBeep();
                return;
            }
        }
    }

    // Список контактов. pick=true — просто выбрать человека (для сообщения).
    // Возвращает индекс, -1 назад, -2 таймаут
    static int ContactsFlow(bool pick) {
        if (!BmoTelegram::Configured()) {
            TextPage(pick ? T("Сообщение") : T("Контакты"), T("Телеграм не подключён:\nнет токена бота.\nСистема > Ключи."),
                     nullptr, T("назад"));
            return -1;
        }
        const auto& contacts = BmoTelegram::Contacts();
        if (contacts.empty()) {
            TextPage(pick ? T("Сообщение") : T("Контакты"),
                     T("Контактов пока нет.\nПусть друзья откроют бота\nи нажмут Старт."), nullptr, T("назад"));
            return -1;
        }
        while (true) {
            std::vector<std::string> rows;
            for (size_t i = 0; i < contacts.size(); i++) {
                std::string line = contacts[i].aliases.empty()
                                       ? contacts[i].name
                                       : contacts[i].aliases[0] + " - " + contacts[i].name;
                if (line.size() > 26) {
                    line = line.substr(0, 25) + "…";
                }
                rows.push_back(line);
            }
            ShowRoot(pick ? T("Сообщение: кому?") : T("Контакты"), T("выбрать"), T("назад"));
            int sel = ListLoop(rows);
            if (sel < 0) {
                return sel;
            }
            if (pick) {
                return sel;
            }
            if (!ContactActions(sel)) {
                return -2;  // таймаут глубоко внутри — закрываем меню целиком
            }
        }
    }

    // Действия с контактом: Написать / Прозвище / Удалить. false — таймаут простоя
    static bool ContactActions(int person) {
        std::string name = BmoTelegram::SpokenName(person);
        while (true) {
            std::vector<std::string> rows = {T("Написать"), T("Прозвище"), T("Удалить")};
            ShowRoot((T("Контакт: ") + name).c_str(), T("выбрать"), T("назад"));
            int sel = ListLoop(rows);
            if (sel == -2) {
                return false;
            }
            if (sel == -1) {
                return true;
            }
            if (sel == 0) {
                if (!MessageToContact(person)) {
                    return false;
                }
            } else if (sel == 1) {
                std::string title = T("Прозвище: ") + name;
                KeyboardResult kr = Keyboard(title.c_str(), "", BmoLang::Current() == BmoLang::kRussian ? 0 : 1);
                if (!kr.ok) {
                    continue;
                }
                std::string alias = kr.text;
                while (!alias.empty() && alias.back() == ' ') {
                    alias.pop_back();
                }
                if (!alias.empty()) {
                    BmoTelegram::AddAlias(person, alias);
                    TextPage(T("Контакты"), T("Запомнила."), T("назад"), T("назад"));
                }
            } else if (sel == 2) {
                std::string ask = T("Удалить ") + name + "?";
                if (TextPage(T("Контакты"), ask, T("удалить"), T("отмена")) == 1) {
                    BmoTelegram::DeleteContact(person);
                    return true;
                }
            }
        }
    }

    // Набрать текст и отправить контакту. false — таймаут простоя
    static bool MessageToContact(int person) {
        std::string name = BmoTelegram::SpokenName(person);
        std::string title = T("Сообщение: ") + name;
        KeyboardResult kr = Keyboard(title.c_str(), "", BmoLang::Current() == BmoLang::kRussian ? 0 : 1);
        if (!kr.ok) {
            return true;
        }
        std::string text = kr.text;
        while (!text.empty() && text.back() == ' ') {
            text.pop_back();
        }
        if (text.empty()) {
            return true;
        }
        std::string shown = name + ":\n" + text + T("\n\nОтправить?");
        if (TextPage(T("Отправить?"), shown, T("отправить"), T("отмена")) != 1) {
            return true;
        }
        InfoPage(T("Телеграм"), T("Отправляю… подождите"));
        std::string sent = text;
        std::string owner = BmoKeys::Get(BmoKeys::kOwner);
        if (!owner.empty()) {
            sent = owner + ": " + text;
        }
        bool ok = BmoTelegram::Send(BmoTelegram::Contacts()[person].chat_id, sent);
        BmoTts::Beep(1, ok ? 1500 : 400, 100, 0);
        TextPage(T("Телеграм"), ok ? T("Отправлено.") : T("Не получилось отправить."), T("назад"), T("назад"));
        return true;
    }

    static int StatusPage() {
        auto& wifi = WifiManager::GetInstance();
        std::string text;
        {
            time_t now_t = 0;
            time(&now_t);
            struct tm lt;
            localtime_r(&now_t, &lt);
            char line[64];
            snprintf(line, sizeof(line), T("Время: %02d:%02d, %02d.%02d.%04d\n"), lt.tm_hour % 100,
                     lt.tm_min % 100, lt.tm_mday % 100, (lt.tm_mon + 1) % 100, (lt.tm_year + 1900) % 10000);
            text += line;
        }
        if (wifi.IsConnected()) {
            text += T("Сеть: ") + wifi.GetSsid() + "\n";
            text += "IP: " + wifi.GetIpAddress() + "\n";
            char sig[32];
            snprintf(sig, sizeof(sig), T("Сигнал: %d дБ\n"), wifi.GetRssi());
            text += sig;
        } else {
            text += T("Сеть: не подключена\n");
        }
        char line[96];
        snprintf(line, sizeof(line), T("Память: %d КБ\n"), (int)(esp_get_free_internal_heap_size() / 1024));
        text += line;
        int64_t up_s = esp_timer_get_time() / 1000000;
        snprintf(line, sizeof(line), T("Аптайм: %d ч %d мин\n"), (int)(up_s / 3600), (int)((up_s / 60) % 60));
        text += line;
        int level = 0;
        bool charging = false, discharging = false;
        if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
            snprintf(line, sizeof(line), T("Батарея: %d%%%s\n"), level,
                     charging ? T(" (заряд)") : (discharging ? T(" (разряд)") : ""));
            text += line;
        }
        snprintf(line, sizeof(line), T("Прошивка: %s %s"), __DATE__, __TIME__);
        text += line;
        return ScrollTextPage(T("Статус"), text);
    }

    static void SettingsPage() {
        static const char* kDesc[3] = {"0 — отправлять сразу", "1 — спросить «Отправить?»",
                                       "2 — спросить и прочитать"};
        int mode = BmoTelegram::ConfirmMode();
        auto render = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_label_set_text(title_, T("Настройки"));
            SetHintLocked(nullptr, T("назад"));
            Label(content_, T("Подтверждение отправки:"), kPadX, 10, kScreenW - 2 * kPadX);
            lv_obj_t* l = Label(content_, T(kDesc[mode]), kPadX, 60, kScreenW - 2 * kPadX);
            SelectStyle(l, true);
        };
        render();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return;
            }
            if (IsLeft(ev)) {
                mode = (mode + 2) % 3;
                BmoTelegram::SetConfirmMode(mode);
                BmoTts::Beep(1, 1400, 40, 0);
                render();
            } else if (IsRight(ev)) {
                mode = (mode + 1) % 3;
                BmoTelegram::SetConfirmMode(mode);
                BmoTts::Beep(1, 1400, 40, 0);
                render();
            } else if (IsOk(ev) || IsBack(ev)) {
                KeyBeep();
                return;
            }
        }
    }

    // ---- Цифры из сегментов (секундомер, погода): как на старых электронных часах ----

    static constexpr unsigned kSegOff = 0x62C7AA;  // погашенный сегмент чуть темнее фона

    struct SegDigit {
        lv_obj_t* seg[7] = {};
        int shown = -99;
    };

    // Сегменты: 0 верх, 1 верх-право, 2 низ-право, 3 низ, 4 низ-лево, 5 верх-лево, 6 середина
    static void MakeDigit(lv_obj_t* parent, SegDigit& d, int x0, int y0, int dw, int dh, int t) {
        int vh = (dh - 3 * t) / 2;
        const int pos[7][4] = {{x0 + t, y0, dw - 2 * t, t},
                               {x0 + dw - t, y0 + t, t, vh},
                               {x0 + dw - t, y0 + 2 * t + vh, t, vh},
                               {x0 + t, y0 + dh - t, dw - 2 * t, t},
                               {x0, y0 + 2 * t + vh, t, vh},
                               {x0, y0 + t, t, vh},
                               {x0 + t, y0 + t + vh, dw - 2 * t, t}};
        for (int i = 0; i < 7; i++) {
            d.seg[i] = Rect(parent, pos[i][0], pos[i][1], pos[i][2], pos[i][3], kSegOff);
        }
        d.shown = -99;
    }

    // value: 0..9 цифра, 10 минус, любое другое — пусто. Вызывать под блокировкой дисплея.
    static void SetDigit(SegDigit& d, int value) {
        if (value == d.shown) {
            return;
        }
        d.shown = value;
        static const uint8_t kMask[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
        uint8_t mask = value >= 0 && value <= 9 ? kMask[value] : (value == 10 ? 0x40 : 0);
        for (int i = 0; i < 7; i++) {
            lv_obj_set_style_bg_color(d.seg[i], lv_color_hex(((mask >> i) & 1) ? kDark : kSegOff), 0);
        }
    }

    // ---- Долгая работа с сетью в отдельной задаче (большой стек для TLS) ----

    struct NetJob {
        std::atomic<int> state{0};  // 0 идёт, 1 готово, 2 пользователь ушёл (задача сама удалит job)
        std::function<void()> fn;
    };

    static void NetTask(void* arg) {
        NetJob* job = static_cast<NetJob*>(arg);
        job->fn();
        int expected = 0;
        if (!job->state.compare_exchange_strong(expected, 1)) {
            delete job;
        }
        vTaskDelete(nullptr);
    }

    // Показывает «Загружаю…» и ждёт fn. true — fn закончила; false — отмена красной, таймаут или нет памяти.
    // Результат fn кладёт в shared_ptr, захваченный лямбдой: если человек ушёл, данные не пропадут.
    static bool RunNet(const char* title, std::function<void()> fn) {
        ShowRoot(title, nullptr, T("отмена"));
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_obj_t* l = Label(content_, T("Загружаю…"), 0, 60, kScreenW);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        }
        NetJob* job = new NetJob();
        job->fn = std::move(fn);
        if (xTaskCreate(&BmoMenu::NetTask, "menu_net", 16384, job, 3, nullptr) != pdPASS &&
            xTaskCreate(&BmoMenu::NetTask, "menu_net", 12288, job, 3, nullptr) != pdPASS) {
            delete job;
            return false;
        }
        const int64_t t0 = esp_timer_get_time();
        while (true) {
            if (job->state.load() == 1) {
                delete job;
                return true;
            }
            BmoButtonEvent ev;
            bool give_up = esp_timer_get_time() - t0 > 40000000;
            if (BmoButtons::TakeEvent(ev) && IsBack(ev)) {
                give_up = true;
            }
            if (give_up) {
                int expected = 0;
                if (job->state.compare_exchange_strong(expected, 2)) {
                    return false;
                }
                delete job;  // успела закончиться, пока решали
                return true;
            }
            FaceTick();
            vTaskDelay(pdMS_TO_TICKS(40));
        }
    }

    static void NoticePage(const char* title, const std::string& text) {
        TextPage(title, text, nullptr, T("назад"));
    }

    // ---- Длинный текст с прокруткой вверх/вниз. -1 назад, -2 таймаут простоя ----

    static int ScrollTextPage(const char* title, const std::string& body) {
        ShowRoot(title, nullptr, T("назад"));
        const int view_h = 176;
        const int bar_x = kScreenW - kPadX + 2;
        lv_obj_t* label = nullptr;
        lv_obj_t* bar = nullptr;
        int total_h = 0;
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_obj_t* box = Rect(content_, 0, 0, kScreenW, view_h, 0, false);
            label = Label(box, body.c_str(), kPadX, 0, kScreenW - 2 * kPadX - 8);
            lv_obj_update_layout(label);
            total_h = (int)lv_obj_get_height(label);
            if (total_h > view_h) {
                int th = std::max(16, view_h * view_h / total_h);
                bar = Rect(content_, bar_x, 0, 4, th, kDark);
                SetCrossLocked(T("листать"));
            }
        }
        const int max_off = std::max(0, total_h - view_h);
        int off = 0;
        auto place = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            lv_obj_set_y(label, -off);
            if (bar != nullptr) {
                int th = std::max(16, view_h * view_h / total_h);
                lv_obj_set_y(bar, max_off > 0 ? (view_h - th) * off / max_off : 0);
            }
        };
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -2;
            }
            if (IsUp(ev) && off > 0) {
                off = std::max(0, off - 54);
                place();
            } else if (IsDown(ev) && off < max_off) {
                off = std::min(max_off, off + 54);
                place();
            } else if (IsBack(ev) || IsOk(ev)) {
                KeyBeep();
                return -1;
            }
        }
    }

    // ---- Секундомер ----

    static std::string LapText(int64_t us) {
        int64_t tenths = us / 100000;
        char b[24];
        snprintf(b, sizeof(b), "%02d:%02d.%d", (int)((tenths / 600) % 100), (int)((tenths / 10) % 60),
                 (int)(tenths % 10));
        return b;
    }

    // Пуск/стоп — треугольник; влево или вправо: круг (пока идёт) или сброс (пока стоит). -1 назад, -2 простой
    static int StopwatchPage() {
        ShowRoot(T("Секундомер"), T("пуск"), T("назад"));
        SegDigit dg[5];  // минуты (2), секунды (2), десятые
        lv_obj_t* lap_box = nullptr;
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            const int dw = 40, dh = 72, t = 8, y0 = 4;
            MakeDigit(content_, dg[0], 39, y0, dw, dh, t);
            MakeDigit(content_, dg[1], 87, y0, dw, dh, t);
            Rect(content_, 139, y0 + dh / 3 - 4, 8, 8, kDark);
            Rect(content_, 139, y0 + 2 * dh / 3 - 4, 8, 8, kDark);
            MakeDigit(content_, dg[2], 157, y0, dw, dh, t);
            MakeDigit(content_, dg[3], 205, y0, dw, dh, t);
            Rect(content_, 249, y0 + dh - 8, 8, 8, kDark);
            MakeDigit(content_, dg[4], 261, y0 + dh / 2, 24, dh / 2, 5);
            lap_box = Rect(content_, 0, 86, kScreenW, 84, 0, false);
        }
        bool running = false;
        int64_t acc = 0, t_start = 0;
        std::vector<int64_t> laps;  // накопленное время в момент каждого круга
        auto show = [&](int64_t us) {
            int64_t tenths = us / 100000;
            int mm = (int)((tenths / 600) % 100), ss = (int)((tenths / 10) % 60), th = (int)(tenths % 10);
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            SetDigit(dg[0], mm / 10);
            SetDigit(dg[1], mm % 10);
            SetDigit(dg[2], ss / 10);
            SetDigit(dg[3], ss % 10);
            SetDigit(dg[4], th);
        };
        auto show_laps = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            lv_obj_clean(lap_box);
            int n = (int)laps.size();
            for (int r = 0; r < 3 && r < n; r++) {
                int idx = n - 1 - r;
                int64_t span = laps[idx] - (idx > 0 ? laps[idx - 1] : 0);
                char name[24];
                snprintf(name, sizeof(name), T("Круг %d"), idx + 1);
                Label(lap_box, name, kPadX + 20, r * 28, 120);
                lv_obj_t* v = Label(lap_box, LapText(span).c_str(), kScreenW - kPadX - 20 - 130, r * 28, 130);
                lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
            }
        };
        auto hints = [&]() {
            SetHint(running ? T("стоп") : T("пуск"), T("назад"));
            SetCross(running ? T("круг") : (acc > 0 ? T("сброс") : nullptr));
        };
        show(0);
        int64_t idle_since = esp_timer_get_time();
        int64_t keepalive = 0;
        while (true) {
            BmoButtonEvent ev;
            bool got = WaitEvent(ev, 50);
            int64_t now = esp_timer_get_time();
            if (running) {
                show(acc + now - t_start);
                if (now - keepalive > 2000000) {
                    BmoAssistant::Instance().NoteButtonActivity();  // экран не засыпает, пока идёт отсчёт
                    keepalive = now;
                }
            }
            if (!got) {
                if (!running && now - idle_since > (int64_t)BMO_MENU_TIMEOUT_S * 1000000) {
                    return -2;
                }
                continue;
            }
            BmoAssistant::Instance().NoteButtonActivity();
            idle_since = now;
            if (ev.type == BMO_EVT_RELEASE) {
                continue;
            }
            if (ev.button == BMO_BTN_MENU) {
                if (ev.type == BMO_EVT_LONG) {
                    ToggleMute();
                }
                continue;
            }
            if (IsBack(ev)) {
                KeyBeep();
                return -1;
            }
            if (IsOk(ev)) {
                KeyBeep();
                if (running) {
                    acc += now - t_start;
                    running = false;
                    show(acc);
                } else {
                    t_start = now;
                    running = true;
                }
                hints();
            } else if (IsLeft(ev) || IsRight(ev)) {
                if (running) {
                    if (laps.size() < 99) {
                        laps.push_back(acc + now - t_start);
                        KeyBeep();
                        show_laps();
                    }
                } else if (acc > 0) {
                    KeyBeep();
                    acc = 0;
                    laps.clear();
                    show(0);
                    show_laps();
                    hints();
                }
            }
        }
    }

    // ---- Погода ----

    struct WeatherCache {
        BmoWeather::Forecast f;
        int64_t at_us = 0;
        bool valid = false;
    };

    static WeatherCache& WCache() {
        static WeatherCache cache;
        return cache;
    }

    static std::string Deg(double t) {
        long n = std::lround(t);
        char b[24];
        snprintf(b, sizeof(b), "%s%ld°", n > 0 ? "+" : "", n);
        return b;
    }

    // 1 — обновить, -1 назад, -2 простой
    static int WeatherView(const BmoWeather::Forecast& f) {
        ShowRoot(T("Погода"), T("заново"), T("назад"));
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            double nt = f.has_now ? f.now_temp : f.t_max[0];
            int code = f.has_now ? f.now_code : f.code[0];
            long n = std::lround(nt);
            int a = (int)(n < 0 ? -n : n);
            if (a > 99) {
                a = 99;
            }
            SegDigit sign, tens, ones;
            MakeDigit(content_, sign, kPadX, 6, 28, 64, 6);
            MakeDigit(content_, tens, kPadX + 34, 6, 34, 64, 7);
            MakeDigit(content_, ones, kPadX + 74, 6, 34, 64, 7);
            SetDigit(sign, n < 0 ? 10 : -1);
            SetDigit(tens, a >= 10 ? a / 10 : -1);
            SetDigit(ones, a % 10);
            Label(content_, "°C", kPadX + 114, 4, 50);
            lv_obj_t* d = Label(content_, T(BmoWeather::Short(code)), 172, 4, kScreenW - 172 - kPadX);
            lv_label_set_long_mode(d, LV_LABEL_LONG_CLIP);
            if (!f.city.empty()) {
                lv_obj_t* c = SmallLabel(content_, f.city.c_str(), 172, 34, kScreenW - 172 - kPadX);
                lv_label_set_long_mode(c, LV_LABEL_LONG_CLIP);
            }
            if (f.rain[0] >= 0) {
                char r[32];
                snprintf(r, sizeof(r), T("осадки %d%%"), f.rain[0]);
                SmallLabel(content_, r, 172, 56, kScreenW - 172 - kPadX);
            }
            Rect(content_, kPadX, 80, kScreenW - 2 * kPadX - 8, 2, kTile);
            static const char* const kWd[7] = {"Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"};
            time_t now_t = 0;
            time(&now_t);
            struct tm lt;
            localtime_r(&now_t, &lt);
            for (int day = 0; day < 3; day++) {
                int y = 88 + day * 28;
                const char* name = day == 0 ? T("Сегодня") : (day == 1 ? T("Завтра") : T(kWd[(lt.tm_wday + 2) % 7]));
                SmallLabel(content_, name, kPadX, y + 3, 108);
                std::string temps = Deg(f.t_max[day]) + "/" + Deg(f.t_min[day]);
                Label(content_, temps.c_str(), kPadX + 104, y, 86);
                lv_obj_t* w = SmallLabel(content_, T(BmoWeather::Short(f.code[day])), kPadX + 190, y + 3,
                                         kScreenW - kPadX - 8 - (kPadX + 190));
                lv_label_set_long_mode(w, LV_LABEL_LONG_CLIP);
            }
        }
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -2;
            }
            if (IsOk(ev)) {
                KeyBeep();
                return 1;
            }
            if (IsBack(ev)) {
                KeyBeep();
                return -1;
            }
        }
    }

    // -1 назад, -2 простой
    static int WeatherPage() {
        bool force = false;
        while (true) {
            WeatherCache& c = WCache();
            bool fresh = c.valid && esp_timer_get_time() - c.at_us < 600000000LL;
            if (!fresh || force) {
                if (!WifiManager::GetInstance().IsConnected()) {
                    NoticePage(T("Погода"), T("Нет подключения к Wi-Fi."));
                    return -1;
                }
                auto res = std::make_shared<BmoWeather::Forecast>();
                if (!RunNet(T("Погода"), [res]() { BmoWeather::Fetch(*res); })) {
                    return -1;
                }
                if (!res->ok) {
                    NoticePage(T("Погода"), T(res->error.c_str()));
                    return -1;
                }
                c.f = *res;
                c.valid = true;
                c.at_us = esp_timer_get_time();
            }
            force = false;
            int r = WeatherView(c.f);
            if (r == 1) {
                force = true;
                continue;
            }
            return r;
        }
    }

    // ---- Календарь (Google): три дня вперёд ----

    static int CalendarPage() {
        if (!BmoGoogle::Configured()) {
            NoticePage(T("Календарь"), T("Google ещё не подключён."));
            return -1;
        }
        if (!WifiManager::GetInstance().IsConnected()) {
            NoticePage(T("Календарь"), T("Нет подключения к Wi-Fi."));
            return -1;
        }
        time_t now_t = 0;
        time(&now_t);
        struct tm today;
        localtime_r(&now_t, &today);
        struct tm midnight = today;
        midnight.tm_hour = 0;
        midnight.tm_min = 0;
        midnight.tm_sec = 0;
        midnight.tm_isdst = -1;
        const time_t from = mktime(&midnight);
        midnight.tm_mday += 3;
        midnight.tm_isdst = -1;
        const time_t to = mktime(&midnight);
        const int today_key = today.tm_year * 400 + today.tm_yday;

        auto text = std::make_shared<std::string>();
        auto ok = std::make_shared<bool>(false);
        bool done = RunNet(T("Календарь"), [text, ok, from, to, today_key]() {
            cJSON* req = cJSON_CreateObject();
            cJSON_AddStringToObject(req, "action", "list_events");
            cJSON_AddNumberToObject(req, "from", (double)from);
            cJSON_AddNumberToObject(req, "to", (double)to);
            cJSON* reply = BmoGoogle::Call(req);
            cJSON_Delete(req);
            if (reply == nullptr || !cJSON_IsTrue(cJSON_GetObjectItem(reply, "ok"))) {
                if (reply != nullptr) {
                    cJSON_Delete(reply);
                }
                return;
            }
            static const char* const kWd[7] = {"Воскресенье", "Понедельник", "Вторник", "Среда",
                                               "Четверг", "Пятница", "Суббота"};
            static const char* const kMon[12] = {"янв", "фев", "мар", "апр", "мая", "июн",
                                                 "июл", "авг", "сен", "окт", "ноя", "дек"};
            cJSON* events = cJSON_GetObjectItem(reply, "events");
            int n = events != nullptr ? cJSON_GetArraySize(events) : 0;
            int last_key = -1, shown = 0;
            for (int i = 0; i < n && shown < 12; i++) {
                cJSON* ev = cJSON_GetArrayItem(events, i);
                cJSON* title = cJSON_GetObjectItem(ev, "title");
                cJSON* start = cJSON_GetObjectItem(ev, "start");
                if (!cJSON_IsString(title) || title->valuestring == nullptr) {
                    continue;
                }
                struct tm lt = {};
                bool has_time = cJSON_IsNumber(start) && !cJSON_IsTrue(cJSON_GetObjectItem(ev, "all_day"));
                time_t tt = cJSON_IsNumber(start) ? (time_t)start->valuedouble : from;
                localtime_r(&tt, &lt);
                int key = lt.tm_year * 400 + lt.tm_yday;
                if (key != last_key) {
                    last_key = key;
                    char head[64];
                    const char* name =
                        key == today_key ? T("Сегодня") : (key == today_key + 1 ? T("Завтра") : T(kWd[lt.tm_wday % 7]));
                    snprintf(head, sizeof(head), "%s%s, %d %s:\n", text->empty() ? "" : "\n", name, lt.tm_mday,
                             T(kMon[lt.tm_mon % 12]));
                    *text += head;
                }
                if (has_time) {
                    char hm[16];
                    snprintf(hm, sizeof(hm), "%02d:%02d  ", lt.tm_hour % 100, lt.tm_min % 100);
                    *text += hm;
                } else {
                    *text += T("весь день: ");
                }
                *text += std::string(title->valuestring) + "\n";
                shown++;
            }
            cJSON_Delete(reply);
            if (text->empty()) {
                *text = T("На три дня вперёд событий нет.");
            }
            *ok = true;
        });
        if (!done) {
            return -1;
        }
        if (!*ok) {
            NoticePage(T("Календарь"), T("Не получилось связаться с Google."));
            return -1;
        }
        return ScrollTextPage(T("Календарь"), *text);
    }

    // ---- Таймеры (общие с голосовыми: «поставь таймер на пять минут») ----

    static std::string LeftText(int64_t due_us) {
        long left = (long)((due_us - esp_timer_get_time() + 999999) / 1000000);
        if (left < 0) {
            left = 0;
        }
        char b[24];
        if (left >= 3600) {
            snprintf(b, sizeof(b), "%ld:%02ld:%02ld", left / 3600, (left / 60) % 60, left % 60);
        } else {
            snprintf(b, sizeof(b), "%ld:%02ld", left / 60, left % 60);
        }
        return b;
    }

    // Выбор минут для нового таймера. Возвращает минуты (1..180), 0 — отмена, -2 простой
    static int TimerSetPage() {
        ShowRoot(T("Новый таймер"), T("запустить"), T("назад"));
        SetCross(T("минуты"));
        SegDigit dg[3];
        {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            MakeDigit(content_, dg[0], 52, 20, 40, 72, 8);
            MakeDigit(content_, dg[1], 100, 20, 40, 72, 8);
            MakeDigit(content_, dg[2], 148, 20, 40, 72, 8);
            Label(content_, T("мин"), 204, 64, 80);
            SmallLabel(content_, T("вправо/влево +1, вверх/вниз +5"), 0, 112, kScreenW);
        }
        int minutes = 5;
        auto show = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            SetDigit(dg[0], minutes >= 100 ? minutes / 100 : -1);
            SetDigit(dg[1], minutes >= 10 ? (minutes / 10) % 10 : -1);
            SetDigit(dg[2], minutes % 10);
        };
        show();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -2;
            }
            int before = minutes;
            if (IsRight(ev)) {
                minutes = std::min(180, minutes + 1);
            } else if (IsLeft(ev)) {
                minutes = std::max(1, minutes - 1);
            } else if (IsUp(ev)) {
                minutes = std::min(180, minutes + 5);
            } else if (IsDown(ev)) {
                minutes = std::max(1, minutes - 5);
            } else if (IsOk(ev)) {
                KeyBeep();
                return minutes;
            } else if (IsBack(ev)) {
                KeyBeep();
                return 0;
            }
            if (minutes != before) {
                show();
            }
        }
    }

    // -1 назад, -2 простой. Остаток времени обновляется раз в секунду.
    static int TimersPage() {
        int sel = 0, top = 0;
        std::vector<std::string> shown;
        int64_t idle_since = esp_timer_get_time();
        bool dirty = true;
        std::vector<BmoAssistant::TimerView> list;
        while (true) {
            if (dirty) {
                ShowRoot(T("Таймеры"), T("отменить"), T("назад"));
                SetCross(T("выбор"));
                dirty = false;
                shown.clear();
            }
            list = BmoAssistant::Instance().TimerList();
            std::vector<std::string> items;
            for (auto& t : list) {
                items.push_back(Shorten(t.label.empty() ? std::string(T("Таймер")) : t.label, 14) + "\t" +
                                LeftText(t.due_us));
            }
            items.push_back(T("+ новый таймер"));
            int count = (int)items.size();
            if (sel >= count) {
                sel = count - 1;
            }
            if (sel < top) {
                top = sel;
            }
            if (sel >= top + kRows) {
                top = sel - kRows + 1;
            }
            if (items != shown) {
                shown = items;
                RenderList(items, sel, top);
                SetHint(sel < (int)list.size() ? T("отменить") : T("создать"), T("назад"));
                SetCross(T("выбор"));
            }
            BmoButtonEvent ev;
            if (!WaitEvent(ev, 1000)) {
                if (esp_timer_get_time() - idle_since > (int64_t)BMO_MENU_TIMEOUT_S * 1000000) {
                    return -2;
                }
                continue;  // прошла секунда: перерисуем остаток
            }
            BmoAssistant::Instance().NoteButtonActivity();
            idle_since = esp_timer_get_time();
            if (ev.type == BMO_EVT_RELEASE) {
                continue;
            }
            if (ev.button == BMO_BTN_MENU) {
                if (ev.type == BMO_EVT_LONG) {
                    ToggleMute();
                }
                continue;
            }
            if (IsUp(ev)) {
                sel = sel > 0 ? sel - 1 : count - 1;
                KeyBeep();
                shown.clear();
            } else if (IsDown(ev)) {
                sel = sel + 1 < count ? sel + 1 : 0;
                KeyBeep();
                shown.clear();
            } else if (IsBack(ev)) {
                KeyBeep();
                return -1;
            } else if (IsOk(ev)) {
                KeyBeep();
                if (sel < (int)list.size()) {
                    std::string what = (list[sel].label.empty() ? std::string(T("Таймер")) : list[sel].label) + T(": осталось ") +
                                       LeftText(list[sel].due_us) + T(".\n\nОтменить?");
                    if (TextPage(T("Отмена таймера"), what, T("отменить"), T("назад")) == 1) {
                        BmoAssistant::Instance().CancelTimer(list[sel].due_us);
                    }
                } else {
                    int m = TimerSetPage();
                    if (m == -2) {
                        return -2;
                    }
                    if (m > 0 && !BmoAssistant::Instance().AddTimer(m * 60)) {
                        NoticePage(T("Таймеры"), T("Слишком много таймеров, сначала отмени какие-нибудь."));
                    }
                }
                dirty = true;
            }
        }
    }

    static int LastAnswerPage() {
        std::string text = BmoAssistant::Instance().LastAnswer();
        if (text.empty()) {
            text = T("Пока нет ответов. Спроси что-нибудь у меня.");
        }
        return ScrollTextPage(T("Последний ответ"), text);
    }

    // ---- Группы «Время» и «Инфо» ----

    static bool TimeGroup() {
        const std::vector<std::string> items = {T("Будильники"), T("Таймеры"), T("Секундомер")};
        int last = 0;
        while (true) {
            ShowRoot(T("Время"), T("открыть"), T("назад"));
            int sel = ListLoop(items, last);
            if (sel == -2) {
                return true;
            }
            if (sel < 0) {
                return false;
            }
            last = sel;
            int r = sel == 0 ? AlarmsPage() : (sel == 1 ? TimersPage() : StopwatchPage());
            if (r == -2) {
                return true;
            }
        }
    }

    static bool InfoGroup() {
        const std::vector<std::string> items = {T("Погода"), T("Календарь"), T("Последний ответ"), T("Статус")};
        int last = 0;
        while (true) {
            ShowRoot(T("Инфо"), T("открыть"), T("назад"));
            int sel = ListLoop(items, last);
            if (sel == -2) {
                return true;
            }
            if (sel < 0) {
                return false;
            }
            last = sel;
            int r = sel == 0 ? WeatherPage() : (sel == 1 ? CalendarPage() : (sel == 2 ? LastAnswerPage() : StatusPage()));
            if (r == -2) {
                return true;
            }
        }
    }

    // ---- Главный экран: сетка из пяти плиток ----

    static void PaintIcon(lv_obj_t* canvas, int idx, unsigned bg_hex) {
        const uint8_t* d = bmo_menu_art::kIcons[idx];
        lv_color_t pal[6];
        pal[0] = lv_color_hex(bg_hex);
        for (int k = 1; k < 6; k++) {
            pal[k] = lv_color_hex(bmo_menu_art::kIconPal[k]);
        }
        for (int y = 0; y < bmo_menu_art::kIconH; y++) {
            for (int x = 0; x < bmo_menu_art::kIconW; x++) {
                lv_canvas_set_px(canvas, x, y, pal[d[y * bmo_menu_art::kIconW + x]], LV_OPA_COVER);
            }
        }
    }

    static void RenderHome(int sel) {
        static const char* const kNames[kHomeCount] = {"Общение", "Время", "Игры", "Инфо", "Система"};
        static const char* const kSubs[kHomeCount] = {"контакты, написать", "будильники, таймеры, секундомер",
                                                      "динозавр, мухи, башни", "погода, календарь, ответ",
                                                      "звук, экран, Wi-Fi, язык"};
        static const int kX[kHomeCount] = {20, 116, 212, 68, 164};
        static const int kY[kHomeCount] = {6, 6, 6, 80, 80};
        static uint16_t icon_px[kHomeCount][28 * 28];
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        ClearContent();
        lv_label_set_text(title_, T("Меню"));
        for (int i = 0; i < kHomeCount; i++) {
            bool s = i == sel;
            int x = kX[i], y = kY[i] - (s ? 4 : 0);
            if (s) {
                lv_obj_t* sh = Rect(content_, x + 3, y + 5, 88, 66, kTileShadow);
                lv_obj_set_style_radius(sh, 10, 0);
            }
            lv_obj_t* t = Rect(content_, x, y, 88, 66, s ? kTileSel : kTile);
            lv_obj_set_style_radius(t, 10, 0);
            int bd = 0;
            if (s) {
                bd = 3;
                lv_obj_set_style_border_width(t, bd, 0);
                lv_obj_set_style_border_color(t, lv_color_hex(kDark), 0);
                lv_obj_set_style_border_opa(t, LV_OPA_COVER, 0);
            }
            lv_obj_t* cv = lv_canvas_create(t);
            lv_canvas_set_buffer(cv, icon_px[i], 28, 28, LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(cv, 30 - bd, 8 - bd);
            lv_obj_remove_flag(cv, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(cv, LV_OBJ_FLAG_SCROLLABLE);
            PaintIcon(cv, i, s ? kTileSel : kTile);
            lv_obj_t* l = SmallLabel(t, T(kNames[i]), -bd, 37 - bd, 88);
            lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(l, lv_color_hex(s ? kDark : kTileText), 0);
        }
        lv_obj_t* sub = SmallLabel(content_, T(kSubs[sel]), 0, 154, kScreenW);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    }

    // Выбор плитки: -1 красная (закрыть меню), -2 таймаут простоя
    static int HomeLoop(int start) {
        int sel = start;
        ShowRoot(T("Меню"), T("войти"), T("выход"));
        SetCross(T("выбор"));
        RenderHome(sel);
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return -2;
            }
            int next = sel;
            if (IsRight(ev)) {
                next = (sel + 1) % kHomeCount;
            } else if (IsLeft(ev)) {
                next = (sel + kHomeCount - 1) % kHomeCount;
            } else if (IsDown(ev)) {
                static const int kDown[kHomeCount] = {3, 3, 4, 0, 2};
                next = kDown[sel];
            } else if (IsUp(ev)) {
                static const int kUp[kHomeCount] = {3, 4, 4, 0, 2};
                next = kUp[sel];
            } else if (IsBack(ev)) {
                return -1;
            } else if (IsOk(ev)) {
                KeyBeep();
                return sel;
            } else {
                continue;
            }
            if (next != sel) {
                sel = next;
                KeyBeep();
                FaceHappy();
                RenderHome(sel);
            }
        }
    }

    // ---- Группы ----
    // Каждая возвращает true, если меню надо закрыть (таймаут простоя), и false — просто вернуться на главный.

    static bool CommsGroup() {
        const std::vector<std::string> items = {T("Контакты"), T("Написать")};
        int last = 0;
        while (true) {
            ShowRoot(T("Общение"), T("открыть"), T("назад"));
            int sel = ListLoop(items, last);
            if (sel == -2) {
                return true;
            }
            if (sel < 0) {
                return false;
            }
            last = sel;
            if (sel == 0) {
                if (ContactsFlow(false) == -2) {
                    return true;
                }
            } else {
                int person = ContactsFlow(true);
                if (person == -2) {
                    return true;
                }
                if (person >= 0 && !MessageToContact(person)) {
                    return true;
                }
            }
        }
    }

    static bool GamesGroup() {
        std::vector<std::string> games;
        for (int g = 0; g < BmoGames::kCount; g++) {
            games.push_back(T(BmoGames::GameName(g)));
        }
        int last = 0;
        while (true) {
            ShowRoot(T("Игры"), T("играть"), T("назад"));
            int g = ListLoop(games, last);
            if (g == -2) {
                return true;
            }
            if (g < 0) {
                return false;
            }
            last = g;
            BmoAssistant::Instance().NoteButtonActivity();
            BmoGames::Play(g);  // игра рисует прямо на панель и возвращается по зелёной кнопке
        }
    }

    // ---- Ключи: веб-страница настройки и сброс устройства ----

    // Пока страница открыта, плата держит в домашней сети маленький веб-сервер (bmo_setup_web.h).
    // На экране: адрес и PIN. Закрывается красной кнопкой.
    static void KeysPage() {
        auto& wifi = WifiManager::GetInstance();
        if (!wifi.IsConnected()) {
            TextPage(T("Ключи"), T("Нужен Wi-Fi.\nСначала подключи плату\nк сети (Система > Wi-Fi)."), nullptr, T("назад"));
            return;
        }
        BmoSetupWeb web;
        if (!web.Start()) {
            TextPage(T("Ключи"), T("Не удалось запустить страницу.\nПопробуй ещё раз."), nullptr, T("назад"));
            return;
        }
        auto render = [&](bool saved) {
            int have = 0;
            for (int i = 0; i < BmoKeys::kOwner; i++) {
                have += BmoKeys::IsSet((BmoKeys::Id)i) ? 1 : 0;
            }
            std::string text = T("Открой в браузере\n(та же Wi-Fi сеть):\nhttp://") + wifi.GetIpAddress() + "\nPIN: " + web.Pin() +
                               T("\n\nЗадано ключей: ") + std::to_string(have) + T(" из ") + std::to_string((int)BmoKeys::kOwner) +
                               (saved ? T("\nСОХРАНЕНО") : "");
            ShowRoot(T("Ключи"), nullptr, T("закрыть"));
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            Label(content_, text.c_str(), kPadX, 0, kScreenW - 2 * kPadX);
        };
        int seen = web.SavedCount();
        render(false);
        TickType_t closes_at = xTaskGetTickCount() + pdMS_TO_TICKS(10 * 60 * 1000);  // страница не висит открытой вечно
        while ((long)(xTaskGetTickCount() - closes_at) < 0) {
            BmoButtonEvent ev;
            if (!WaitEvent(ev, 500)) {
                if (web.SavedCount() != seen || web.Locked()) {
                    seen = web.SavedCount();
                    render(seen > 0);
                    if (web.Locked()) {
                        break;
                    }
                }
                continue;
            }
            BmoAssistant::Instance().NoteButtonActivity();
            if (IsBack(ev) || IsOk(ev)) {
                KeyBeep();
                break;
            }
        }
        web.Stop();
    }

    // «Сброс»: стирает всю память платы (ключи, токены, Telegram-контакты, рекорды и сохранения игр,
    // будильники, сохранённые Wi-Fi сети) и перезагружает плату в состояние «первый запуск».
    static void FactoryResetPage() {
        if (TextPage(T("Сброс"), T("Удалит ВСЁ: ключи, токены,\nконтакты, историю, рекорды,\nбудильники и Wi-Fi.\nЭто нельзя отменить."), T("дальше"), T("отмена")) != 1) {
            return;
        }
        if (TextPage(T("Сброс"), T("Точно стереть всё\nи перезагрузить BMO?"), T("стереть"), T("отмена")) != 1) {
            return;
        }
        InfoPage(T("Сброс"), T("Стираю…"));
        nvs_flash_deinit();
        esp_err_t err = nvs_flash_erase();
        if (err != ESP_OK) {
            ESP_LOGE("BMO", "factory reset: nvs_flash_erase failed: %s", esp_err_to_name(err));
            nvs_flash_init();
            TextPage(T("Сброс"), T("Не получилось стереть.\nПопробуй ещё раз."), nullptr, T("назад"));
            return;
        }
        InfoPage(T("Сброс"), T("Готово. Перезагрузка…"));
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    }

    static bool SystemGroup() {
        static const char* const kSendMode[3] = {"сразу", "спросить", "с чтением"};
        int last = 0;
        while (true) {
            auto& wifi = WifiManager::GetInstance();
            auto* codec = Board::GetInstance().GetAudioCodec();
            auto* backlight = Board::GetInstance().GetBacklight();
            char vol[16], bri[16];
            snprintf(vol, sizeof(vol), "%d", (codec->output_volume() + 5) / 10);
            snprintf(bri, sizeof(bri), "%d%%", backlight != nullptr ? (int)backlight->brightness() : 100);
            std::vector<std::string> items = {
                std::string(T("Громкость")) + "\t" + vol,
                std::string(T("Яркость")) + "\t" + bri,
                std::string(T("Микрофон")) + "\t" + (BmoAssistant::Instance().IsMicMuted() ? T("выкл") : T("вкл")),
                std::string("Wi-Fi\t") + (wifi.IsConnected() ? Shorten(wifi.GetSsid(), 14) : std::string(T("нет"))),
                std::string(T("Отправка")) + "\t" + T(kSendMode[std::min(2, std::max(0, BmoTelegram::ConfirmMode()))]),
                std::string(T("Язык / Lang")) + "\t" + BmoLang::Name(),
                std::string(T("Ключи")),
                std::string(T("Сброс"))};
            ShowRoot(T("Система"), T("открыть"), T("назад"));
            int sel = ListLoop(items, last);
            if (sel == -2) {
                return true;
            }
            if (sel < 0) {
                return false;
            }
            last = sel;
            switch (sel) {
                case 0:
                    ShowRoot(T("Громкость"), T("готово"), T("назад"));
                    VolumePage();
                    break;
                case 1:
                    ShowRoot(T("Яркость"), T("готово"), T("назад"));
                    BrightnessPage();
                    break;
                case 2:
                    ToggleMute();  // переключаем прямо в списке, значение справа обновится
                    break;
                case 3:
                    WifiConnectFlow();
                    break;
                case 4:
                    SettingsPage();
                    break;
                case 5:
                    BmoLang::Next();  // меню сразу перерисуется на новом языке
                    break;
                case 6:
                    KeysPage();
                    break;
                default:
                    FactoryResetPage();
                    break;
            }
        }
    }

    static void RootPage() {
        int sel = 0;
        while (true) {
            sel = HomeLoop(sel);
            if (sel < 0) {
                return;  // красная или таймаут — меню закрывается
            }
            bool leave = false;
            switch (sel) {
                case 0:
                    leave = CommsGroup();
                    break;
                case 1:
                    leave = TimeGroup();
                    break;
                case 2:
                    leave = GamesGroup();
                    break;
                case 3:
                    leave = InfoGroup();
                    break;
                default:
                    leave = SystemGroup();
                    break;
            }
            if (leave) {
                return;
            }
        }
    }

    // ---- Часы и будильники ----

    // Яркость ночных часов (00:00-07:00), шаг 10 %. false — таймаут простоя
    static bool NightPctPage() {
        int pct = BmoAlarms::NightClockPct();
        auto render = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_label_set_text(title_, T("Ночные часы"));
            SetHintLocked(nullptr, T("назад"));
            char buf[64];
            snprintf(buf, sizeof(buf), T("Яркость с 00 до 7:\n%d%%"), pct);
            Label(content_, buf, kPadX, 30, kScreenW - 2 * kPadX);
        };
        render();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return false;
            }
            if (IsLeft(ev)) {
                pct = pct > 10 ? pct - 10 : 10;
            } else if (IsRight(ev)) {
                pct = pct < 100 ? pct + 10 : 100;
            } else if (IsOk(ev) || IsBack(ev)) {
                KeyBeep();
                return true;
            } else {
                continue;
            }
            BmoAlarms::SetNightClockPct(pct);
            BmoTts::Beep(1, 1400, 40, 0);
            render();
        }
    }

    // Редактор будильника (index < 0 — новый): статус, час, минуты, дни недели, сохранить/удалить.
    // Крестовина вверх/вниз — строка, влево/вправо — значение; в строке «Дни» ОК отмечает день.
    // false — таймаут простоя
    static bool AlarmEditor(int index) {
        BmoAlarm a;
        bool is_new = index < 0;
        if (!is_new) {
            a = BmoAlarms::List()[index];
        }
        int row = 0;
        int day_cursor = 0;
        auto render = [&]() {
            auto display = Board::GetInstance().GetDisplay();
            DisplayLockGuard lock(display);
            ClearContent();
            lv_label_set_text(title_, is_new ? T("Новый будильник") : T("Будильник"));
            SetHintLocked(T("выбрать"), T("отмена"));
            char buf[64];
            snprintf(buf, sizeof(buf), T("Статус: %s"), a.on ? T("вкл") : T("выкл"));
            SelectStyle(Label(content_, buf, kPadX, 0, kScreenW - 2 * kPadX), row == 0);
            snprintf(buf, sizeof(buf), T("Час: %02d"), a.hour);
            SelectStyle(Label(content_, buf, kPadX, kRowH, kScreenW - 2 * kPadX), row == 1);
            snprintf(buf, sizeof(buf), T("Минуты: %02d"), a.min);
            SelectStyle(Label(content_, buf, kPadX, 2 * kRowH, kScreenW - 2 * kPadX), row == 2);
            lv_obj_t* days_title = Label(content_, T("Дни:"), kPadX, 3 * kRowH, 66);
            SelectStyle(days_title, row == 3);
            static const char* const day_names[7] = {"пн", "вт", "ср", "чт", "пт", "сб", "вс"};
            for (int d = 0; d < 7; d++) {
                const char* day = T(day_names[d]);
                // латинские сокращения шире русских: рисуем их мелким шрифтом
                lv_obj_t* l = BmoLang::Current() == BmoLang::kRussian
                                  ? Label(content_, day, 82 + d * 32, 3 * kRowH, 30)
                                  : SmallLabel(content_, day, 82 + d * 32, 3 * kRowH + 3, 31);
                bool enabled = ((a.weekdays >> d) & 1) != 0;
                SelectStyle(l, enabled);
                if (row == 3 && d == day_cursor) {
                    lv_obj_set_style_text_color(l, lv_color_hex(0xC62828), 0);  // курсор дня — красным
                }
            }
            SelectStyle(Label(content_, T("Сохранить"), kPadX, 4 * kRowH, kScreenW - 2 * kPadX), row == 4);
            if (!is_new) {
                SelectStyle(Label(content_, T("Удалить"), kPadX, 5 * kRowH, kScreenW - 2 * kPadX), row == 5);
            }
        };
        render();
        while (true) {
            BmoButtonEvent ev;
            if (!PageEvent(ev)) {
                return false;
            }
            int rows_count = is_new ? 5 : 6;
            if (IsUp(ev)) {
                row = (row + rows_count - 1) % rows_count;
            } else if (IsDown(ev)) {
                row = (row + 1) % rows_count;
            } else if (IsLeft(ev) || IsRight(ev)) {
                int step = IsRight(ev) ? 1 : -1;
                if (row == 0) {
                    a.on = !a.on;
                } else if (row == 1) {
                    a.hour = (a.hour + step + 24) % 24;
                } else if (row == 2) {
                    a.min = (a.min + step + 60) % 60;
                } else if (row == 3) {
                    day_cursor = (day_cursor + step + 7) % 7;
                }
            } else if (IsOk(ev)) {
                if (row == 0) {
                    a.on = !a.on;
                } else if (row == 3) {
                    a.weekdays ^= (1 << day_cursor);
                } else if (row == 4) {
                    // разовый: ближайшее время (сегодня, если ещё не прошло, иначе завтра)
                    if (a.weekdays == 0) {
                        time_t now_t = 0;
                        time(&now_t);
                        struct tm lt;
                        localtime_r(&now_t, &lt);
                        bool passed = lt.tm_hour * 60 + lt.tm_min >= a.hour * 60 + a.min;
                        lt.tm_mday += passed ? 1 : 0;
                        lt.tm_hour = 12;
                        lt.tm_isdst = -1;
                        mktime(&lt);
                        a.once_days = BmoAlarms::LocalDays(lt);
                    }
                    if (is_new) {
                        if (!BmoAlarms::Add(a)) {
                            TextPage(T("Будильники"), T("Больше восьми будильников не помню."), nullptr, T("назад"));
                        }
                    } else {
                        BmoAlarms::Update(index, a);
                    }
                    KeyBeep();
                    return true;
                } else if (row == 5 && !is_new) {
                    BmoAlarms::Remove(index);
                    KeyBeep();
                    return true;
                }
            } else if (IsBack(ev)) {
                KeyBeep();
                return true;
            }
            render();
        }
    }

    // Строка будильника на языке меню: "07:00 · пн ср пт" / "07:00 · разовый"
    static std::string AlarmRow(const BmoAlarm& a) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%02d:%02d · ", a.hour % 100, a.min % 100);
        std::string out = a.on ? "" : T("выкл ");
        out += buf;
        if (a.weekdays == 0) {
            return out + T("разовый");
        }
        static const char* const day_names[7] = {"пн", "вт", "ср", "чт", "пт", "сб", "вс"};
        const char* sep = "";
        for (int d = 0; d < 7; d++) {
            if ((a.weekdays >> d) & 1) {
                out += sep;
                out += T(day_names[d]);
                sep = " ";
            }
        }
        return out;
    }

    // Список будильников + «+ новый» + «Ночные часы: NN%». -2 наверх = таймаут простоя
    static int AlarmsPage() {
        while (true) {
            std::vector<std::string> rows;
            for (auto& a : BmoAlarms::List()) {
                rows.push_back(AlarmRow(a));
            }
            rows.push_back(T("+ новый будильник"));
            char night[48];
            snprintf(night, sizeof(night), T("Ночные часы: %d%%"), BmoAlarms::NightClockPct());
            rows.push_back(night);
            ShowRoot(T("Часы и будильники"), T("выбрать"), T("назад"));
            int sel = ListLoop(rows);
            if (sel == -2) {
                return -2;
            }
            if (sel == -1) {
                return 0;
            }
            size_t alarms_count = BmoAlarms::List().size();
            if ((size_t)sel < alarms_count) {
                if (!AlarmEditor((int)sel)) {
                    return -2;
                }
            } else if ((size_t)sel == alarms_count) {
                if (!AlarmEditor(-1)) {
                    return -2;
                }
            } else {
                if (!NightPctPage()) {
                    return -2;
                }
            }
        }
    }

    // ---- Кнопки вне меню ----

    // Большая цифра по центру (громкость/яркость), убирается через 1,5 с
    static void ShowNumTemp(int value) {
        char buf[16];
        snprintf(buf, sizeof(buf), "num:%d", value);
        Board::GetInstance().GetDisplay()->SetEmotion(buf);
        num_hide_us_ = esp_timer_get_time() + 1500000;
    }

    static void AdjustVolume(int step) {
        auto* codec = Board::GetInstance().GetAudioCodec();
        int level = (codec->output_volume() + 5) / 10 + step;
        level = level < 0 ? 0 : (level > 10 ? 10 : level);
        if (level != (codec->output_volume() + 5) / 10) {
            codec->SetOutputVolume(level * 10);
        }
        if (level > 0) {
            BmoTts::Beep(1, 1000, 60, 0);
        }
        ShowNumTemp(level);
    }

    static void AdjustBrightness(int step) {
        auto* backlight = Board::GetInstance().GetBacklight();
        int pct = backlight != nullptr ? backlight->brightness() : 100;
        pct += step;
        pct = pct < 10 ? 10 : (pct > 100 ? 100 : pct);
        BmoAssistant::Instance().SetBrightnessPercent(pct);
        BmoTts::Beep(1, 1400, 40, 0);
        ShowNumTemp(pct);
    }

    // ---- Задача меню ----

    static void TaskEntry(void* arg) {
        while (true) {
            UpdateMicIcon();
            if (num_hide_us_ != 0 && esp_timer_get_time() > num_hide_us_) {
                num_hide_us_ = 0;
                if (!BmoAssistant::Instance().IsBusy()) {
                    Board::GetInstance().GetDisplay()->SetEmotion("neutral");
                }
            }
            BmoButtonEvent ev;
            if (!WaitEvent(ev, 500)) {
                continue;
            }
            auto& bmo = BmoAssistant::Instance();
            bmo.NoteButtonActivity();

            // Долгое зажатие зелёной или треугольника — вкл/выкл микрофона (в любом режиме,
            // обрабатывается и внутри меню через PageEvent)
            if (ev.type == BMO_EVT_LONG && (ev.button == BMO_BTN_MENU || ev.button == BMO_BTN_OK)) {
                ToggleMute();
                continue;
            }
            if (ev.button == BMO_BTN_MENU) {
                if (ev.type == BMO_EVT_PRESS) {
                    if (!bmo.IsStarted()) {
                        continue;  // ассистент ещё не запустился (нет сети) — меню не открываем
                    }
                    EnsureUi();
                    bmo.SetMenuActive(true);
                    KeyBeep();
                    face_active_ = true;
                    face_frame_ = -1;
                    RootPage();
                    face_active_ = false;
                    HideRoot();
                    bmo.SetMenuActive(false);
                    Board::GetInstance().GetDisplay()->SetEmotion("neutral");
                }
                continue;
            }
            if (!bmo.IsStarted() || bmo.IsMenuActive()) {
                continue;
            }
            // Вне меню: крестовина — громкость (вверх/вниз) и яркость (вправо/влево),
            // красная — как BOOT: Бима слушает
            if (ev.type != BMO_EVT_PRESS && ev.type != BMO_EVT_REPEAT) {
                continue;
            }
            switch (ev.button) {
                case BMO_BTN_UP:
                    AdjustVolume(+1);
                    break;
                case BMO_BTN_DOWN:
                    AdjustVolume(-1);
                    break;
                case BMO_BTN_RIGHT:
                    AdjustBrightness(+10);
                    break;
                case BMO_BTN_LEFT:
                    AdjustBrightness(-10);
                    break;
                case BMO_BTN_BACK:
                    KeyBeep();
                    bmo.OnButton();
                    break;
                default:
                    break;
            }
        }
        vTaskDelete(nullptr);
    }

    // Статические члены (определения — под классом)
    static lv_obj_t* root_;       // полный экран поверх лица
    static lv_obj_t* title_;      // заголовок страницы
    static lv_obj_t* content_;    // область страницы (очищается при смене)
    static lv_obj_t* face_;       // мини-лицо BMO в шапке
    static lv_obj_t* cross_group_;  // подсказка: жёлтая крестовина + слово
    static lv_obj_t* cross_hint_;
    static int face_frame_;
    static int64_t face_happy_until_us_;
    static bool face_active_;
    static lv_obj_t* ok_group_;   // подсказка: синий треугольник + слово
    static lv_obj_t* ok_hint_;
    static lv_obj_t* back_group_; // подсказка справа внизу: красный кружок + слово
    static lv_obj_t* back_hint_;
    static lv_obj_t* icon_root_;  // иконка «микрофон выключен» (всегда поверх)
    static lv_obj_t* input_label_;  // строка ввода клавиатуры
    static bool icon_shown_;
    static int saved_row_;
    static int saved_col_;
    static int64_t num_hide_us_;  // когда убрать большую цифру громкости/яркости (0 — не показана)
    static EventGroupHandle_t scan_events_;  // BIT0: WIFI_EVENT_SCAN_DONE (скан Wi-Fi в меню)
};

// Определения статических членов
inline lv_obj_t* BmoMenu::root_ = nullptr;
inline lv_obj_t* BmoMenu::title_ = nullptr;
inline lv_obj_t* BmoMenu::content_ = nullptr;
inline lv_obj_t* BmoMenu::face_ = nullptr;
inline lv_obj_t* BmoMenu::cross_group_ = nullptr;
inline lv_obj_t* BmoMenu::cross_hint_ = nullptr;
inline int BmoMenu::face_frame_ = -1;
inline int64_t BmoMenu::face_happy_until_us_ = 0;
inline bool BmoMenu::face_active_ = false;
inline lv_obj_t* BmoMenu::ok_group_ = nullptr;
inline lv_obj_t* BmoMenu::ok_hint_ = nullptr;
inline lv_obj_t* BmoMenu::back_group_ = nullptr;
inline lv_obj_t* BmoMenu::back_hint_ = nullptr;
inline lv_obj_t* BmoMenu::icon_root_ = nullptr;
inline lv_obj_t* BmoMenu::input_label_ = nullptr;
inline bool BmoMenu::icon_shown_ = false;
inline int BmoMenu::saved_row_ = 0;
inline int BmoMenu::saved_col_ = 0;
inline int64_t BmoMenu::num_hide_us_ = 0;
inline EventGroupHandle_t BmoMenu::scan_events_ = nullptr;

#endif  // BMO_MENU_H
