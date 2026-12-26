#ifndef BMO_SUBTITLE_H
#define BMO_SUBTITLE_H

// The text under BMO's face. A short one sits at the bottom. One that is taller than the screen takes the
// whole screen and moves up by itself while BMO speaks, so that the words being said stay near
// the middle. All methods must be called with the display locked.

#include <algorithm>
#include <cstdint>

#include <lvgl.h>

class BmoSubtitle {
public:
    // Call after the label's text has changed. `bar` is the panel that holds the label.
    void Layout(lv_obj_t* bar, lv_obj_t* label, int screen_height) {
        Stop();
        label_ = label;
        lv_obj_set_height(bar, LV_SIZE_CONTENT);
        lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
        lv_obj_update_layout(bar);
        const int text_height = lv_obj_get_height(label);
        if (lv_obj_get_height(bar) > screen_height) {
            lv_obj_set_height(bar, screen_height);
            lv_obj_align(label, LV_ALIGN_TOP_MID, 0, kMargin - lv_obj_get_style_pad_top(bar, LV_PART_MAIN));
            const int view = screen_height - 2 * kMargin;  // the case covers about 10 px at the edges
            travel_ = std::max(0, text_height - view);
            const int64_t speech_ms = SpeechMs(lv_label_get_text(label));
            delay_ms_ = (uint32_t)(speech_ms * (view / 2) / text_height);
            move_ms_ = (uint32_t)(speech_ms * travel_ / text_height);
        }
        lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    // The voice has started: move the long text along with it (once per text)
    void Start() {
        if (label_ == nullptr || travel_ <= 0) {
            return;
        }
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, label_);
        lv_anim_set_exec_cb(&a, &BmoSubtitle::Move);
        lv_anim_set_values(&a, 0, -travel_);
        lv_anim_set_delay(&a, delay_ms_);
        lv_anim_set_duration(&a, move_ms_);
        lv_anim_start(&a);
        travel_ = 0;
    }

    void Stop() {
        travel_ = 0;
        if (label_ != nullptr) {
            lv_anim_delete(label_, &BmoSubtitle::Move);
            lv_obj_set_style_translate_y(label_, 0, 0);
        }
    }

private:
    static constexpr int kMargin = 12;

    static void Move(void* label, int32_t y) { lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(label), y, 0); }

    // How long the voice needs for the text: about 0.085 s per letter, more for digits (measured, with
    // the speed of BmoTts::kSpeedUp)
    static int64_t SpeechMs(const char* text) {
        int64_t ms = 0;
        for (const char* p = text; *p != '\0'; p++) {
            const unsigned char c = (unsigned char)*p;
            if (c >= '0' && c <= '9') {
                ms += 210;
            } else if ((c & 0xC0) != 0x80) {
                ms += 85;
            }
        }
        return ms;
    }

    lv_obj_t* label_ = nullptr;
    int travel_ = 0;  // px the text has to move; 0: it fits, or it is already moving
    uint32_t delay_ms_ = 0;
    uint32_t move_ms_ = 0;
};

#endif  // BMO_SUBTITLE_H
