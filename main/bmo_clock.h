#ifndef BMO_CLOCK_H
#define BMO_CLOCK_H

// Big seven-segment digits (black on the face's green), only the lit segments are drawn. Used for the
// clock while BMO says the time, and for the volume level. They cover the whole screen (the face and
// the subtitle) until the next emotion. Drawn with plain rectangles, so no font is needed. All methods
// must be called with the display locked.

#include <lvgl.h>

class BmoClock {
public:
    // `hhmm`: four digits, e.g. "2222"
    void ShowTime(const char* hhmm, int width, int height) {
        Prepare(width, height);
        NightStyle(false);
        for (int d = 0; d < 4; d++) {
            SetDigit(time_digit_[d], hhmm[d] >= '0' && hhmm[d] <= '9' ? hhmm[d] - '0' : -1);
        }
        lv_obj_remove_flag(time_group_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(number_group_, LV_OBJ_FLAG_HIDDEN);
        Raise();
    }

    // Ночные часы: белые цифры на чёрном фоне (светится только то, что горит)
    void ShowTimeNight(const char* hhmm, int width, int height) {
        Prepare(width, height);
        NightStyle(true);
        for (int d = 0; d < 4; d++) {
            SetDigit(time_digit_[d], hhmm[d] >= '0' && hhmm[d] <= '9' ? hhmm[d] - '0' : -1);
        }
        lv_obj_remove_flag(time_group_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(number_group_, LV_OBJ_FLAG_HIDDEN);
        Raise();
    }

    // one to three big digits, 0..100 (the volume 0..10 and the brightness percent), centered
    void ShowNumber(int value, int width, int height) {
        Prepare(width, height);
        if (value < 0) {
            value = 0;
        }
        if (value > 999) {
            value = 999;
        }
        int count = value >= 100 ? 3 : (value >= 10 ? 2 : 1);
        int digits[3];
        for (int d = 0; d < count; d++) {
            digits[d] = value % 10;
            value /= 10;
        }
        const int total = count * kNumWidth + (count - 1) * kNumGap;
        int x = (width - total) / 2;
        for (int d = 0; d < 3; d++) {
            lv_obj_set_x(number_digit_[d].box, x);
            SetDigit(number_digit_[d], d < count ? digits[count - 1 - d] : -1);
            x += kNumWidth + kNumGap;
        }
        lv_obj_add_flag(time_group_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(number_group_, LV_OBJ_FLAG_HIDDEN);
        Raise();
    }

    void Hide() {
        if (root_ != nullptr) {
            lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        }
    }

private:
    static constexpr int kDigitWidth = 50;
    static constexpr int kDigitHeight = 104;
    static constexpr int kThick = 11;
    static constexpr int kPairGap = 12;
    static constexpr int kColonWidth = 26;
    static constexpr int kNumWidth = 84;
    static constexpr int kNumHeight = 160;
    static constexpr int kNumThick = 18;
    static constexpr int kNumGap = 24;

    // segments a b c d e f g as bits 0..6
    static constexpr unsigned char kSegments[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

    struct Digit {
        lv_obj_t* box = nullptr;
        lv_obj_t* segment[7] = {};
    };

    lv_obj_t* root_ = nullptr;
    lv_obj_t* time_group_ = nullptr;
    lv_obj_t* number_group_ = nullptr;
    lv_obj_t* colon_[2] = {};
    Digit time_digit_[4];
    Digit number_digit_[3];

    // Дневной стиль: чёрные сегменты на зелёном; ночной: белые на чёрном
    void NightStyle(bool night) {
        lv_obj_set_style_bg_color(root_, lv_color_hex(night ? 0x000000 : 0x6BD4B5), 0);
        unsigned seg = night ? 0xFFFFFF : 0x10201A;
        for (int d = 0; d < 4; d++) {
            for (int s = 0; s < 7; s++) {
                lv_obj_set_style_bg_color(time_digit_[d].segment[s], lv_color_hex(seg), 0);
            }
        }
        lv_obj_set_style_bg_color(colon_[0], lv_color_hex(seg), 0);
        lv_obj_set_style_bg_color(colon_[1], lv_color_hex(seg), 0);
    }

    static lv_obj_t* Rect(lv_obj_t* parent, int x, int y, int w, int h, unsigned color, int opa_cover = 1) {
        lv_obj_t* r = lv_obj_create(parent);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, x, y);
        lv_obj_set_size(r, w, h);
        if (opa_cover != 0) {
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(r, lv_color_hex(color), 0);
            lv_obj_set_style_radius(r, 3, 0);
        }
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        return r;
    }

    // a digit: an invisible box with seven segments inside
    static Digit MakeDigit(lv_obj_t* parent, int x, int y, int W, int H, int T) {
        Digit d;
        d.box = Rect(parent, x, y, W, H, 0, 0);
        const int mid = H / 2 - T / 2;
        const int horizontal = W - 2 * T - 2;
        const int upper = mid - T / 2 - 2;      // length of the upper vertical segments
        const int lower = H - T - mid - T - 1;  // and of the lower ones
        const unsigned black = 0x10201A;
        d.segment[0] = Rect(d.box, T + 1, 0, horizontal, T, black);                 // a
        d.segment[1] = Rect(d.box, W - T, T / 2 + 1, T, upper, black);              // b
        d.segment[2] = Rect(d.box, W - T, mid + T, T, lower, black);                // c
        d.segment[3] = Rect(d.box, T + 1, H - T, horizontal, T, black);             // d
        d.segment[4] = Rect(d.box, 0, mid + T, T, lower, black);                    // e
        d.segment[5] = Rect(d.box, 0, T / 2 + 1, T, upper, black);                  // f
        d.segment[6] = Rect(d.box, T + 1, mid, horizontal, T, black);               // g
        return d;
    }

    // only the lit segments are shown; value < 0: nothing
    static void SetDigit(Digit& d, int value) {
        for (int s = 0; s < 7; s++) {
            bool lit = value >= 0 && value <= 9 && ((kSegments[value] >> s) & 1);
            if (lit) {
                lv_obj_remove_flag(d.segment[s], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(d.segment[s], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    void Raise() {
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(root_);
    }

    void Prepare(int width, int height) {
        if (root_ != nullptr) {
            return;
        }
        root_ = Rect(lv_screen_active(), 0, 0, width, height, 0x6BD4B5);
        lv_obj_set_style_radius(root_, 0, 0);
        time_group_ = Rect(root_, 0, 0, width, height, 0, 0);
        number_group_ = Rect(root_, 0, 0, width, height, 0, 0);

        const int total = 4 * kDigitWidth + 2 * kPairGap + kColonWidth;
        const int x0 = (width - total) / 2;
        const int y0 = (height - kDigitHeight) / 2;
        const int xs[4] = {x0, x0 + kDigitWidth + kPairGap, x0 + 2 * kDigitWidth + kPairGap + kColonWidth,
                           x0 + 3 * kDigitWidth + 2 * kPairGap + kColonWidth};
        for (int d = 0; d < 4; d++) {
            time_digit_[d] = MakeDigit(time_group_, xs[d], y0, kDigitWidth, kDigitHeight, kThick);
        }
        const int colon_x = x0 + 2 * kDigitWidth + kPairGap + (kColonWidth - kThick) / 2;
        colon_[0] = Rect(time_group_, colon_x, y0 + kDigitHeight / 2 - 24, kThick, kThick, 0x10201A);
        colon_[1] = Rect(time_group_, colon_x, y0 + kDigitHeight / 2 + 13, kThick, kThick, 0x10201A);

        const int ny = (height - kNumHeight) / 2;
        for (int d = 0; d < 3; d++) {
            number_digit_[d] = MakeDigit(number_group_, 0, ny, kNumWidth, kNumHeight, kNumThick);
        }
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
};

#endif  // BMO_CLOCK_H
