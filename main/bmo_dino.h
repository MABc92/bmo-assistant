// BMO: Динозаврик (как Chrome T-Rex).
// Картинки и размеры взяты из t-rex-runner (BSD-3-Clause, см. bmo_dino_art.h), физика —
// по тем же правилам, но скорости подобраны под экран 320 пикселей (см. bmo_games_config.h).
// Управление: вверх / треугольник / красная — прыжок; вниз — пригнуться (в воздухе — быстрее
// упасть); зелёная — выход. Игра не знает про ESP-IDF и работает через BmoGameHost.

#pragma once

#include <cmath>
#include <cstdint>

#include "bmo_dino_art.h"
#include "bmo_game_host.h"
#include "bmo_games_config.h"
#include "bmo_gfx.h"

class BmoDino {
public:
    explicit BmoDino(BmoGameHost& host) : h_(host) {}

    // Играет, пока не нажмут «зелёную» (выход). Возвращает, когда игра закрыта.
    void Run() {
        using namespace bmo;
        if (!rend_.Init([this](const uint16_t* b, int x0, int y0, int x1, int y1) {
                h_.Present(b, x0, y0, x1, y1);
            })) {
            return;
        }
        InitArt();
        hi_ = h_.GetHi(0);
        ResetGame();
        state_ = kWaiting;
        tr_.ForceFull();
        int64_t last = h_.NowUs();
        while (true) {
            int64_t now = h_.NowUs();
            float dt = (float)(now - last) / 1e6f;
            last = now;
            if (dt > 0.05f) {
                dt = 0.05f;  // после паузы не «прыгаем» вперёд
            }
            uint8_t pressed = h_.TakePressed();
            uint8_t held = h_.Held();
            if (pressed & kKeyMenu) {
                break;
            }
            Update(dt, pressed, held);
            BuildAndRender();
            h_.Alive();
            h_.FrameEnd();
        }
        rend_.Shutdown();
    }

    // Для проверок на Mac
    bmo::Renderer& renderer() { return rend_; }
    int score() const { return score_; }
    bool crashed() const { return state_ == kCrashed; }
    bool running() const { return state_ == kRunning; }
    float speed() const { return speed_; }
    bool ducking() const { return ducking_; }
    float dino_y() const { return dino_y_; }
    // Ближайшее препятствие впереди динозавра: расстояние до него (пикс) и тип; -1 — нет
    float NextObstacleDistance(int* type = nullptr, int* ytop = nullptr) const {
        float best = -1;
        for (const auto& o : obs_) {
            if (!o.used) {
                continue;
            }
            float d = o.x - (BMO_DINO_X + 40);
            if (d > -o.w - 60 && (best < 0 || d < best)) {
                best = d;
                if (type != nullptr) {
                    *type = o.type;
                }
                if (ytop != nullptr) {
                    *ytop = o.ytop;
                }
            }
        }
        return best;
    }

private:
    using Rect = bmo::Rect;

    // ---- геометрия (как в Chrome, сдвинуто под наш экран) ----
    static constexpr int kHorizonY = BMO_DINO_HORIZON_Y;
    static constexpr int kDinoW = 44, kDinoH = 47, kDuckW = 59;
    static constexpr int kDinoTop = kHorizonY - 34;       // верх стоящего динозавра
    static constexpr int kFeet = kDinoTop + kDinoH;       // низ динозавра и препятствий
    static constexpr int kMaxObs = 6, kMaxClouds = 3;

    enum State { kWaiting, kRunning, kCrashed };
    enum { kSlotDino = 0, kSlotGround = 1, kSlotCloud = 2, kSlotObs = 5, kSlotScore = 11, kSlotOver = 12,
           kSlotRestart = 13, kSlots = 16 };

    struct Box {
        int x, y, w, h;
    };
    static constexpr Box kRunBoxes[6] = {{22, 0, 17, 16}, {1, 18, 30, 9}, {10, 35, 14, 8},
                                         {1, 24, 29, 5},  {5, 30, 21, 4}, {9, 34, 15, 4}};
    static constexpr Box kDuckBox[1] = {{1, 18, 55, 25}};
    static constexpr Box kSmallBoxes[3] = {{0, 7, 5, 27}, {4, 0, 6, 34}, {10, 4, 7, 14}};
    static constexpr Box kLargeBoxes[3] = {{0, 12, 7, 38}, {8, 0, 7, 49}, {13, 10, 10, 38}};
    static constexpr Box kPteroBoxes[5] = {{15, 15, 16, 5}, {18, 21, 24, 6}, {2, 14, 4, 3},
                                           {6, 10, 4, 7},   {10, 8, 6, 9}};

    struct Obs {
        bool used = false;
        int type = 0;  // 0 малый кактус, 1 большой, 2 птеродактиль
        int size = 1;
        float x = 0;
        int ytop = 0, w = 0, h = 0;
        float gap = 0;       // сколько свободного места нужно за ним до следующего
        float speed_off = 0; // птеродактили летят чуть быстрее/медленнее
    };
    struct Cloud {
        bool used = false;
        float x = 0;
        int y = 0;
    };

    BmoGameHost& h_;
    bmo::Renderer rend_;
    bmo::Tracker<kSlots> tr_;
    uint16_t pal_[4] = {0, bmo::Hex(0x535353), bmo::Hex(0xF7F7F7), bmo::Hex(0xDADADA)};
    uint16_t bg_ = bmo::Hex(0xF7F7F7);
    bmo::Img trex_, cloud_, ptero_, cs_, cl_, digits_, over_, restart_, horizon_;

    State state_ = kWaiting;
    float speed_ = BMO_DINO_START_SPEED;
    float dist_ = 0, run_time_ = 0, state_time_ = 0;
    float dino_y_ = 0, vy_ = 0;  // высота над землёй и скорость вверх
    bool ducking_ = false;
    float jump_buf_ = 0;         // нажали «прыжок» чуть раньше приземления — прыгнем сразу
    float ground_off_ = 0;
    float anim_t_ = 0;
    float flash_t_ = 0;
    int score_ = 0, hi_ = 0, milestone_ = 0;
    Obs obs_[kMaxObs];
    Cloud clouds_[kMaxClouds];
    float cloud_gap_ = 0;

    // Прямоугольники предметов этого кадра (чтобы не считать дважды)
    Rect dino_r_, score_r_, over_r_, restart_r_;
    int dino_frame_x_ = 0, dino_cell_w_ = kDinoW;

    void InitArt() {
        using namespace bmo_dino_art;
        trex_ = {kTrex, kTrexW, kTrexH};
        cloud_ = {kCloud, kCloudW, kCloudH};
        ptero_ = {kPtero, kPteroW, kPteroH};
        cs_ = {kCactusS, kCactusSW, kCactusSH};
        cl_ = {kCactusL, kCactusLW, kCactusLH};
        digits_ = {kDigits, kDigitsW, kDigitsH};
        over_ = {kGameOver, kGameOverW, kGameOverH};
        restart_ = {kRestart, kRestartW, kRestartH};
        horizon_ = {kHorizon, kHorizonW, kHorizonH};
    }

    void ResetGame() {
        speed_ = BMO_DINO_START_SPEED;
        dist_ = 0;
        run_time_ = 0;
        dino_y_ = 0;
        vy_ = 0;
        ducking_ = false;
        jump_buf_ = 0;
        score_ = 0;
        milestone_ = 0;
        flash_t_ = 0;
        for (auto& o : obs_) {
            o.used = false;
        }
    }

    float Rand01() { return (float)(h_.Rand() & 0xFFFF) / 65536.0f; }
    int RandRange(int lo, int hi) { return lo + (int)(h_.Rand() % (uint32_t)(hi - lo + 1)); }

    static bool JumpKey(uint8_t k) { return (k & (kKeyUp | kKeyOk | kKeyBack)) != 0; }

    // ---------------- логика ----------------

    void Update(float dt, uint8_t pressed, uint8_t held) {
        anim_t_ += dt;
        state_time_ += dt;
        UpdateClouds(dt);
        switch (state_) {
            case kWaiting:
                if (JumpKey(pressed)) {
                    state_ = kRunning;
                    state_time_ = 0;
                    StartJump();
                }
                break;
            case kRunning:
                UpdateRunning(dt, pressed, held);
                break;
            case kCrashed:
                if (state_time_ * 1000.0f > BMO_DINO_RESTART_DELAY_MS && (JumpKey(pressed) || (pressed & kKeyDown))) {
                    ResetGame();
                    state_ = kRunning;
                    state_time_ = 0;
                    h_.Sfx(kSfxStart);
                }
                break;
        }
    }

    void StartJump() {
        vy_ = BMO_DINO_JUMP_SPEED;
        dino_y_ = 0.01f;
        ducking_ = false;
        h_.Sfx(kSfxJump);
    }

    void UpdateRunning(float dt, uint8_t pressed, uint8_t held) {
        run_time_ += dt;
        speed_ = std::min(speed_ + BMO_DINO_ACCEL * dt, (float)BMO_DINO_MAX_SPEED);
        dist_ += speed_ * dt;
        score_ = (int)(dist_ * 0.025f);
        ground_off_ += speed_ * dt;

        // прыжок и приседание
        bool on_ground = dino_y_ <= 0.0f;
        if (JumpKey(pressed)) {
            jump_buf_ = 0.12f;
        } else if (jump_buf_ > 0) {
            jump_buf_ -= dt;
        }
        if (on_ground && jump_buf_ > 0) {
            StartJump();
            jump_buf_ = 0;
            on_ground = false;
        }
        bool down = (held & kKeyDown) != 0;
        ducking_ = on_ground && down;
        if (!on_ground) {
            float g = BMO_DINO_GRAVITY * (down ? BMO_DINO_DROP_FACTOR : 1.0f);
            vy_ -= g * dt;
            dino_y_ += vy_ * dt;
            if (dino_y_ <= 0) {
                dino_y_ = 0;
                vy_ = 0;
            }
        }

        // препятствия
        for (auto& o : obs_) {
            if (o.used) {
                o.x -= (speed_ + o.speed_off) * dt;
                if (o.x + o.w < 0) {
                    o.used = false;
                }
            }
        }
        MaybeSpawnObstacle();

        // рубеж в 100 очков: мигание счёта и звук
        if (score_ / 100 > milestone_) {
            milestone_ = score_ / 100;
            flash_t_ = 0.9f;
            h_.Sfx(kSfxMilestone);
        }
        if (flash_t_ > 0) {
            flash_t_ -= dt;
        }

        if (Collides()) {
            state_ = kCrashed;
            state_time_ = 0;
            ducking_ = false;
            if (score_ > hi_) {
                hi_ = score_;
                h_.SetHi(0, hi_);
            }
            h_.Sfx(kSfxDie);
        }
    }

    void MaybeSpawnObstacle() {
        if (run_time_ < 1.6f) {
            return;  // первые полторы секунды — без препятствий
        }
        // Хвост самого дальнего препятствия + нужный за ним зазор должен уйти с экрана
        float last_end = -1e9f;
        bool any = false;
        for (auto& o : obs_) {
            if (o.used) {
                any = true;
                last_end = std::max(last_end, o.x + o.w + o.gap);
            }
        }
        if (any && last_end >= bmo::kScreenW) {
            return;  // ещё рано
        }
        Obs* slot = nullptr;
        for (auto& o : obs_) {
            if (!o.used) {
                slot = &o;
                break;
            }
        }
        if (slot == nullptr) {
            return;
        }
        Obs o;
        o.used = true;
        bool ptero = speed_ >= BMO_DINO_PTERO_MIN_SPEED && (int)(h_.Rand() % 100) < BMO_DINO_PTERO_CHANCE;
        float frame_speed = speed_ / 60.0f;  // как у Chrome: пикселей за кадр при 60 к/с
        float min_gap;
        if (ptero) {
            o.type = 2;
            o.size = 1;
            o.w = 46;
            o.h = 40;
            static const int kTops[3] = {kHorizonY - 27, kHorizonY - 52, kHorizonY - 77};
            o.ytop = kTops[h_.Rand() % 3];
            o.speed_off = (h_.Rand() & 1 ? 0.8f : -0.8f) * 60.0f;
            min_gap = 150;
        } else {
            bool large = (h_.Rand() & 1) != 0;
            o.type = large ? 1 : 0;
            int w1 = large ? 25 : 17;
            o.h = large ? 50 : 35;
            bool multi = large ? speed_ >= BMO_DINO_START_SPEED * 7.0f / 6.0f : true;
            // большие кактусы «в три» — только на скорости, когда успеваешь перепрыгнуть
            int max_size = multi ? (speed_ >= BMO_DINO_LARGE_TRIPLE_SPEED || !large ? 3 : 2) : 1;
            o.size = RandRange(1, max_size);
            o.w = w1 * o.size;
            o.ytop = kFeet - o.h;
            min_gap = 120;
        }
        o.x = (float)bmo::kScreenW;
        float gap = o.w * frame_speed + min_gap * BMO_DINO_GAP_COEF + speed_ * BMO_DINO_GAP_TIME;
        o.gap = gap + Rand01() * gap * 0.5f;
        *slot = o;
    }

    void UpdateClouds(float dt) {
        float last_x = -1e9f;
        bool any = false;
        for (auto& c : clouds_) {
            if (c.used) {
                c.x -= 14.0f * dt;
                if (c.x + 46 < 0) {
                    c.used = false;
                } else {
                    any = true;
                    last_x = std::max(last_x, c.x);
                }
            }
        }
        if (!any || last_x < bmo::kScreenW - 46 - cloud_gap_) {
            for (auto& c : clouds_) {
                if (!c.used) {
                    c.used = true;
                    c.x = (float)bmo::kScreenW;
                    c.y = RandRange(32, 100);
                    cloud_gap_ = (float)RandRange(110, 340);
                    break;
                }
            }
        }
    }

    // Пересечение «рамок» динозавра и препятствия (рамки как в Chrome)
    bool Collides() {
        int dx = BMO_DINO_X;
        int dy = kDinoTop - (int)dino_y_;
        const Box* db = ducking_ ? kDuckBox : kRunBoxes;
        int dn = ducking_ ? 1 : 6;
        for (const auto& o : obs_) {
            if (!o.used) {
                continue;
            }
            int ox = (int)o.x;
            if (ox > dx + 60 || ox + o.w < dx) {
                continue;
            }
            Box ob[5];
            int on;
            const Box* src;
            if (o.type == 2) {
                src = kPteroBoxes;
                on = 5;
                for (int i = 0; i < on; i++) {
                    ob[i] = src[i];
                }
            } else {
                src = o.type == 0 ? kSmallBoxes : kLargeBoxes;
                on = 3;
                for (int i = 0; i < 3; i++) {
                    ob[i] = src[i];
                }
                if (o.size > 1) {  // как в Chrome: средний прямоугольник растягивается
                    ob[1].w = o.w - ob[0].w - ob[2].w;
                    ob[2].x = o.w - ob[2].w;
                }
            }
            for (int i = 0; i < dn; i++) {
                for (int j = 0; j < on; j++) {
                    int ax0 = dx + db[i].x, ay0 = dy + db[i].y, ax1 = ax0 + db[i].w, ay1 = ay0 + db[i].h;
                    int bx0 = ox + ob[j].x, by0 = o.ytop + ob[j].y, bx1 = bx0 + ob[j].w, by1 = by0 + ob[j].h;
                    if (ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // ---------------- рисование ----------------

    int DinoFrameX() const {
        if (state_ == kCrashed) {
            return 220;
        }
        bool air = dino_y_ > 0;
        if (state_ == kWaiting) {
            return (std::fmod(anim_t_, 2.6f) > 2.45f) ? 44 : 0;  // иногда моргает
        }
        if (air) {
            return 0;
        }
        int phase = (int)(anim_t_ * 12.0f) & 1;
        if (ducking_) {
            return phase ? 323 : 264;
        }
        return phase ? 132 : 88;
    }

    void BuildAndRender() {
        using namespace bmo;
        tr_.Begin();
        // динозавр
        dino_frame_x_ = DinoFrameX();
        bool duck_cell = dino_frame_x_ >= 264;
        dino_cell_w_ = duck_cell ? kDuckW : kDinoW;
        int dy = kDinoTop - (int)dino_y_;
        dino_r_ = MakeRect(BMO_DINO_X, dy, dino_cell_w_, kDinoH);
        tr_.Set(0, dino_r_, (uint32_t)dino_frame_x_);
        // земля: движется — перерисовываем полосу
        tr_.Set(kSlotGround, MakeRect(0, kHorizonY, kScreenW, 12), (uint32_t)ground_off_);
        for (int i = 0; i < kMaxClouds; i++) {
            if (clouds_[i].used) {
                tr_.Set(kSlotCloud + i, MakeRect((int)clouds_[i].x, clouds_[i].y, 46, 14), (uint32_t)clouds_[i].x);
            }
        }
        for (int i = 0; i < kMaxObs; i++) {
            if (obs_[i].used) {
                int fr = obs_[i].type == 2 ? (int)(anim_t_ * 6.0f) & 1 : 0;
                tr_.Set(kSlotObs + i, MakeRect((int)obs_[i].x, obs_[i].ytop, obs_[i].w, obs_[i].h),
                        (uint32_t)((int)obs_[i].x * 4 + fr));
            }
        }
        // счёт
        bool score_visible = flash_t_ <= 0 || ((int)(flash_t_ * 7.0f) & 1) == 0;
        score_r_ = MakeRect(130, 8, 178, 14);
        if (state_ != kWaiting || hi_ > 0) {
            tr_.Set(kSlotScore, score_r_, (uint32_t)(score_ * 2 + (score_visible ? 1 : 0)) ^ ((uint32_t)hi_ << 20));
        }
        if (state_ == kCrashed) {
            over_r_ = MakeRect((kScreenW - over_.w) / 2, 70, over_.w, over_.h);
            restart_r_ = MakeRect((kScreenW - restart_.w) / 2, 70 + over_.h + 12, restart_.w, restart_.h);
            tr_.Set(kSlotOver, over_r_, 1);
            tr_.Set(kSlotRestart, restart_r_, 1);
        }

        Rect rects[64];
        int n = tr_.Collect(rects, 64);
        n = MergeRects(rects, n);
        rend_.Render(rects, n, [this](Canvas& c) { DrawScene(c); });
        tr_.Commit();
    }

    void DrawDigits(bmo::Canvas& c, int x, int y, int value, int count) {
        for (int i = count - 1; i >= 0; i--) {
            int d = value % 10;
            value /= 10;
            c.Blit(digits_, d * 10, 0, 10, 13, x + i * 12, y, pal_);
        }
    }

    void DrawScene(bmo::Canvas& c) {
        c.FillAll(bg_);
        for (int i = 0; i < kMaxClouds; i++) {
            if (clouds_[i].used) {
                c.Blit(cloud_, (int)clouds_[i].x, clouds_[i].y, pal_);
            }
        }
        // земля
        int sx = (int)ground_off_ % horizon_.w;
        int first = std::min(bmo::kScreenW, horizon_.w - sx);
        c.Blit(horizon_, sx, 0, first, 12, 0, kHorizonY, pal_);
        if (first < bmo::kScreenW) {
            c.Blit(horizon_, 0, 0, bmo::kScreenW - first, 12, first, kHorizonY, pal_);
        }
        // препятствия
        for (const auto& o : obs_) {
            if (!o.used) {
                continue;
            }
            int x = (int)o.x;
            if (o.type == 2) {
                int fr = (int)(anim_t_ * 6.0f) & 1;
                c.Blit(ptero_, fr * 46, 0, 46, 40, x, o.ytop, pal_);
            } else {
                const bmo::Img& im = o.type == 0 ? cs_ : cl_;
                int w1 = o.type == 0 ? 17 : 25;
                int srcx = (o.size == 1) ? 0 : (o.size == 2 ? w1 : w1 * 3);
                c.Blit(im, srcx, 0, o.w, o.h, x, o.ytop, pal_);
            }
        }
        // динозавр
        c.Blit(trex_, dino_frame_x_, 0, dino_cell_w_, kDinoH, dino_r_.x0, dino_r_.y0, pal_);
        // счёт: HI 00000  00000
        if (state_ != kWaiting || hi_ > 0) {
            bool vis = flash_t_ <= 0 || ((int)(flash_t_ * 7.0f) & 1) == 0;
            if (hi_ > 0) {
                c.Blit(digits_, 100, 0, 10, 13, 134, 8, pal_);  // H
                c.Blit(digits_, 110, 0, 10, 13, 146, 8, pal_);  // I
                DrawDigits(c, 170, 8, std::min(hi_, 99999), 5);
            }
            if (vis) {
                DrawDigits(c, 244, 8, std::min(score_, 99999), 5);
            }
        }
        if (state_ == kCrashed) {
            c.Blit(over_, over_r_.x0, over_r_.y0, pal_);
            c.Blit(restart_, restart_r_.x0, restart_r_.y0, pal_);
        }
    }
};
