// BMO: «Стрельба по мухам» — аркада в духе Galaga. Спрайты, звуки и правила — свои
// (ничего из Namco не используется). Весь экран 320x240 горизонтально.
// Управление: влево/вправо — двигать корабль; треугольник / вверх / красная — огонь
// (при удержании стреляет сама); зелёная — выход. Из последней мухи волны может выпасть аптечка
// (+1 жизнь, всего не больше 3) и/или улучшение оружия (урон x2, двойной выстрел через раз).
// Каждый 5-й уровень — босс-раунд: огромная муха с полоской HP выпускает маленьких, а после смерти
// из неё вылетает рой (половина обычного строя). Пикируют по 1 мухе на уровнях 1-5, по 2 на 6-10 и т.д. Настройки — bmo_games_config.h.
// Игра не знает про ESP-IDF и работает через BmoGameHost (поэтому её проверяют на Mac).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "bmo_galaga_art.h"
#include "bmo_game_host.h"
#include "bmo_games_config.h"
#include "bmo_gfx.h"

class BmoGalaga {
public:
    explicit BmoGalaga(BmoGameHost& host) : h_(host) {}

    void Run() {
        using namespace bmo;
        if (!rend_.Init([this](const uint16_t* b, int x0, int y0, int x1, int y1) {
                h_.Present(b, x0, y0, x1, y1);
            })) {
            return;
        }
        InitArt();
        hi_ = h_.GetHi(1);
        InitStars();
        state_ = kTitle;
        tr_.ForceFull();
        int64_t last = h_.NowUs();
        while (true) {
            int64_t now = h_.NowUs();
            float dt = (float)(now - last) / 1e6f;
            last = now;
            if (dt > 0.05f) {
                dt = 0.05f;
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

    // ---- для проверок на Mac ----
    bmo::Renderer& renderer() { return rend_; }
    int score() const { return score_; }
    int level() const { return level_; }
    int lives() const { return lives_; }
    bool game_over() const { return state_ == kGameOver; }
    bool playing() const { return state_ == kPlaying; }
    bool ship_alive() const { return ship_alive_; }
    float ship_cx() const { return ship_x_ + kShipW / 2.0f; }
    // Самая выгодная цель: x центра мухи, которую стоит расстрелять (-1 — нет), и угроза слева/справа
    struct View {
        float target_x = -1;
        bool danger = false;
        float danger_x = 0;
    };
    View Look() const {
        View v;
        float best = 1e9f;
        for (int i = 0; i < kMaxEn; i++) {
            const Enemy& e = en_[i];
            if (!e.alive || !Visible(e)) {
                continue;
            }
            float cx = e.x + EnW(e) / 2.0f;
            float d = std::fabs(cx - ship_cx()) + (240.0f - e.y) * 0.1f;
            if (d < best) {
                best = d;
                v.target_x = cx;
            }
            if (e.state == kDive && e.y > 40 && e.y < kShipY && std::fabs(e.tx + EnW(e) / 2.0f - ship_cx()) < 26) {
                v.danger = true;
                v.danger_x = e.tx + EnW(e) / 2.0f;
            } else if (e.state == kDive && e.y > 120 && e.y < kShipY && std::fabs(cx - ship_cx()) < 20) {
                v.danger = true;
                v.danger_x = cx;
            }
        }
        for (const auto& b : eb_) {
            if (b.used && b.y > 120 && std::fabs(b.x - ship_cx()) < 14 && b.y < kShipY + 8) {
                v.danger = true;
                v.danger_x = b.x;
            }
        }
        return v;
    }
    void SetStartLevel(int n) { start_level_ = n; }
    bool BossAlive() const {
        for (const auto& e : en_) {
            if (e.alive && e.kind == 3) return true;
        }
        return false;
    }
    int BossHp() const {
        for (const auto& e : en_) {
            if (e.alive && e.kind == 3) return e.hp;
        }
        return 0;
    }
    bool up_dmg() const { return up_dmg_; }
    bool up_dbl() const { return up_dbl_; }
    int ItemsFalling() const {
        int n = 0;
        for (const auto& i : items_) n += i.used ? 1 : 0;
        return n;
    }
    // x центра падающей аптечки/улучшения, -1 если нет
    float ItemX() const {
        for (const auto& i : items_) {
            if (i.used) return i.x + kItemSize / 2.0f;
        }
        return -1;
    }
    int AliveEnemies() const {
        int n = 0;
        for (const auto& e : en_) {
            n += e.alive ? 1 : 0;
        }
        return n;
    }

private:
    using Rect = bmo::Rect;
    static constexpr int kShipW = 15, kShipH = 16, kShipY = 214;
    static constexpr int kFlyW = 13, kFlyH = 11, kBossW = 17, kBossH = 15;
    static constexpr int kMaxEn = 28, kMaxPB = 6, kMaxEB = 8, kMaxEx = 4, kStars = 24, kMaxItems = 3;
    static constexpr int kItemSize = 11;
    static constexpr int kBigW = 34, kBigH = 30;
    static constexpr int kGridX0 = 64, kCellW = 24, kCellH = 18, kGridY0 = 30;
    static constexpr int kHudY = 3;

    enum State { kTitle, kPlaying, kGameOver };
    enum EnState { kEnter, kForm, kDive, kReturn };
    enum {
        kSlotShip = 0, kSlotPB = 1, kSlotEB = 7, kSlotEx = 15, kSlotEn = 19, kSlotStar = 47,
        kSlotScore = 71, kSlotHi = 72, kSlotLives = 73, kSlotBan1 = 74, kSlotBan2 = 75, kSlotItem = 76,
        kSlotUpg = 79, kSlotBar = 80, kSlots = 84
    };

    struct Enemy {
        bool alive = false;
        uint8_t kind = 0;     // 0 фиолетовая, 1 красная, 2 босс-муха строя (зелёный), 3 БОЛЬШОЙ босс раунда
        int hp = 1;
        float flash = 0;      // вспышка при попадании (большой босс)
        bool temp = false;    // маленькая муха из босса: улетела вниз — пропала, в строй не возвращается
        bool has_start = false;  // вылетает из точки (sx0,sy0), а не из-за края экрана
        float sx0 = 0, sy0 = 0, xoff = 0;
        bool hit = false;     // босс уже получил попадание
        uint8_t state = kEnter;
        int col = 0, row = 0;
        float x = 0, y = 0;   // левый верхний угол спрайта
        float t = 0, delay = 0;
        float x0 = 0, y0 = 0, tx = 0, dir = 1;  // старт пике, точка цели (где был корабль в момент старта)
        int shots = 0;
        bool from_left = true;
    };
    struct Bullet {
        bool used = false;
        float x = 0, y = 0;
        int dmg = 1;
    };
    struct Item {
        bool used = false;
        int type = 0;  // 0 аптечка, 1 урон x2, 2 двойной выстрел
        float x = 0, y = 0;
    };
    struct Expl {
        bool used = false;
        float t = 0;
        int cx = 0, cy = 0, big = 0;
    };
    struct Star {
        float x = 0, y = 0, v = 0;
        int size = 1;
        uint8_t shade = 0;
    };

    BmoGameHost& h_;
    bmo::Renderer rend_;
    bmo::Tracker<kSlots> tr_;
    Rect rects_[256];

    // палитры (индекс 0 — прозрачно): 1 M, 2 D, 3 W, 4 E, 5 P, 6 Y
    uint16_t pal_purple_[7], pal_red_[7], pal_green_[7], pal_ship_[7];
    uint8_t big_a_[kBigW * kBigH], big_b_[kBigW * kBigH];
    bmo::Img img_big_a_, img_big_b_;
    uint16_t pal_flash_[7];
    uint8_t fly_a_[kFlyW * kFlyH], fly_b_[kFlyW * kFlyH], boss_a_[kBossW * kBossH], boss_b_[kBossW * kBossH],
        ship_[kShipW * kShipH];
    bmo::Img img_fly_a_, img_fly_b_, img_boss_a_, img_boss_b_, img_ship_;

    State state_ = kTitle;
    Enemy en_[kMaxEn];
    Bullet pb_[kMaxPB], eb_[kMaxEB];
    Item items_[kMaxItems];
    Expl ex_[kMaxEx];
    Star st_[kStars];
    float ship_x_ = 152;
    bool ship_alive_ = false;
    float respawn_t_ = 0, inv_t_ = 0, fire_cd_ = 0;
    int lives_ = 0, score_ = 0, hi_ = 0, level_ = 1, shot_n_ = 0;
    bool up_dmg_ = false, up_dbl_ = false;  // улучшения оружия
    float anim_t_ = 0, sway_phase_ = 0, attack_t_ = 0, banner_t_ = 0, clear_t_ = 0, over_t_ = 0, state_t_ = 0;
    int start_level_ = 1, boss_hp_max_ = 1;
    float boss_phase_ = 0, mini_t_ = 0;
    float dive_v_ = BMO_GAL_DIVE_SPEED;
    int attack_n_ = 1;
    float ebullet_v_ = BMO_GAL_ENEMY_BULLET;

    float Rand01() { return (float)(h_.Rand() & 0xFFFF) / 65536.0f; }

    // ---------------- картинки ----------------

    static void Decode(const char* const* rows, int w, int hgt, uint8_t* out) {
        for (int y = 0; y < hgt; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t v = 0;
                switch (rows[y][x]) {
                    case 'M': case 'T': v = 1; break;
                    case 'D': case 'U': v = 2; break;
                    case 'W': v = 3; break;
                    case 'E': case 'R': v = 4; break;
                    case 'P': case 'L': v = 5; break;
                    case 'Y': v = 6; break;
                    default: v = 0; break;
                }
                out[y * w + x] = v;
            }
        }
    }

    void InitArt() {
        using namespace bmo_galaga_art;
        using bmo::Hex;
        Decode(kFlyA, kFlyAW, kFlyAH, fly_a_);
        Decode(kFlyB, kFlyBW, kFlyBH, fly_b_);
        Decode(kBossA, kBossAW, kBossAH, boss_a_);
        Decode(kBossB, kBossBW, kBossBH, boss_b_);
        Decode(kShip, kShipW, kShipH, ship_);
        img_fly_a_ = {fly_a_, kFlyW, kFlyH};
        img_fly_b_ = {fly_b_, kFlyW, kFlyH};
        img_boss_a_ = {boss_a_, kBossW, kBossH};
        img_boss_b_ = {boss_b_, kBossW, kBossH};
        img_ship_ = {ship_, kShipW, kShipH};
        for (int y = 0; y < kBigH; y++) {  // большой босс — маленький, увеличенный вдвое
            for (int x = 0; x < kBigW; x++) {
                big_a_[y * kBigW + x] = boss_a_[(y / 2) * kBossW + x / 2];
                big_b_[y * kBigW + x] = boss_b_[(y / 2) * kBossW + x / 2];
            }
        }
        img_big_a_ = {big_a_, kBigW, kBigH};
        img_big_b_ = {big_b_, kBigW, kBigH};
        for (int i = 1; i < 7; i++) pal_flash_[i] = Hex(0xFFFFFF);
        pal_flash_[0] = 0;
        const uint16_t wing = Hex(0x9FD6FF), eye = Hex(0xFFFFFF), pupil = Hex(0x101020), horn = Hex(0xFFD23C);
        uint16_t p_purple[7] = {0, Hex(0xA64BE0), Hex(0x5E1F94), wing, eye, pupil, horn};
        uint16_t p_red[7] = {0, Hex(0xE03030), Hex(0x8F1A1A), wing, eye, pupil, horn};
        uint16_t p_green[7] = {0, Hex(0x2FC25B), Hex(0x15702F), wing, eye, pupil, horn};
        // у корабля индексы: 1 T, 2 U, 3 W, 4 R, 5 L, 6 Y — перевод букв в Decode: T=1 U=2 W=3 R=4 L=5 Y=6
        uint16_t p_ship[7] = {0, Hex(0x2FD0C8), Hex(0x157A78), Hex(0xFFFFFF), Hex(0xE03030), Hex(0x8FF3EE), Hex(0xFFD23C)};
        memcpy(pal_purple_, p_purple, sizeof(p_purple));
        memcpy(pal_red_, p_red, sizeof(p_red));
        memcpy(pal_green_, p_green, sizeof(p_green));
        memcpy(pal_ship_, p_ship, sizeof(p_ship));
    }

    // ---------------- шрифт 5x7 (латиница, цифры) ----------------

    static const uint8_t* Glyph(char ch) {
        static const uint8_t kFont[38][7] = {
            {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
            {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E},
            {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
            {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
            {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
            {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
            {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E},
            {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
            {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
            {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
            {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
            {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
            {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
            {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
            {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
            {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
            {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
            {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F},
            {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}};
        static const uint8_t kBlank[7] = {0, 0, 0, 0, 0, 0, 0};
        if (ch >= '0' && ch <= '9') return kFont[ch - '0'];
        if (ch >= 'A' && ch <= 'Z') return kFont[10 + ch - 'A'];
        if (ch == '-') return kFont[36];
        if (ch == '!') return kFont[37];
        return kBlank;
    }

    static int TextW(const char* s, int scale) { return (int)strlen(s) * 6 * scale - scale; }

    static void DrawText(bmo::Canvas& c, int x, int y, const char* s, int scale, uint16_t col) {
        for (; *s; s++, x += 6 * scale) {
            const uint8_t* g = Glyph(*s);
            for (int r = 0; r < 7; r++) {
                for (int b = 0; b < 5; b++) {
                    if (g[r] & (0x10 >> b)) {
                        if (scale == 1) {
                            c.Pixel(x + b, y + r, col);
                        } else {
                            c.Fill(x + b * scale, y + r * scale, scale, scale, col);
                        }
                    }
                }
            }
        }
    }

    // ---------------- игра ----------------

    static int EnW(const Enemy& e) { return e.kind == 3 ? kBigW : (e.kind == 2 ? kBossW : kFlyW); }
    static int EnH(const Enemy& e) { return e.kind == 3 ? kBigH : (e.kind == 2 ? kBossH : kFlyH); }
    static bool Visible(const Enemy& e) { return !(e.state == kEnter && e.delay > 0); }

    void InitStars() {
        for (auto& s : st_) {
            s.x = (float)(h_.Rand() % 320);
            s.y = (float)(h_.Rand() % 240);
            int k = (int)(h_.Rand() % 4);
            static const float kV[4] = {12, 20, 32, 48};
            s.v = kV[k];
            s.shade = (uint8_t)k;
            s.size = k == 3 ? 2 : 1;
        }
    }

    void NewGame() {
        score_ = 0;
        lives_ = BMO_GAL_LIVES;
        level_ = start_level_;
        up_dmg_ = up_dbl_ = false;
        shot_n_ = 0;
        for (auto& i : items_) i.used = false;
        for (auto& b : pb_) b.used = false;
        for (auto& b : eb_) b.used = false;
        for (auto& e : ex_) e.used = false;
        ship_x_ = (320 - kShipW) / 2.0f;
        ship_alive_ = true;
        inv_t_ = 1.0f;
        fire_cd_ = 0;
        state_ = kPlaying;
        StartWave();
    }

    bool IsBossLevel() const { return level_ % BMO_GAL_BOSS_EVERY == 0; }

    void SetDifficulty() {
        float lv = (float)(level_ - 1);
        dive_v_ = std::min(BMO_GAL_DIVE_SPEED + BMO_GAL_DIVE_SPEED_STEP * lv, (float)BMO_GAL_DIVE_SPEED_MAX);
        ebullet_v_ = std::min(BMO_GAL_ENEMY_BULLET + 5.0f * lv, 170.0f);
        // по 1 пикирующей мухе на уровнях 1-5, по 2 на 6-10, по 3 на 11-15 ...
        attack_n_ = 1 + (level_ - 1) / BMO_GAL_DIVE_STEP_LEVELS;
    }

    void StartWave() {
        for (auto& e : en_) e.alive = false;
        SetDifficulty();
        banner_t_ = 1.8f;
        clear_t_ = 0;
        if (IsBossLevel()) {
            // босс-раунд: одна огромная муха, HP растёт с каждым боссом
            int k = level_ / BMO_GAL_BOSS_EVERY;
            Enemy& e = en_[0];
            e = Enemy();
            e.alive = true;
            e.kind = 3;
            boss_hp_max_ = BMO_GAL_BOSS_HP_BASE + BMO_GAL_BOSS_HP_STEP * (k - 1);
            e.hp = boss_hp_max_;
            e.state = kEnter;
            e.x = (320 - kBigW) / 2.0f;
            e.y = -kBigH;
            boss_phase_ = 0;
            mini_t_ = 2.5f;
            attack_t_ = 1e9f;
            return;
        }
        int n = 0, idx = 0;
        for (int row = 0; row < 4; row++) {
            for (int col = 0; col < 8; col++) {
                if (row == 0 && (col < 2 || col > 5)) {
                    continue;
                }
                Enemy& e = en_[n++];
                e = Enemy();
                e.alive = true;
                e.row = row;
                e.col = col;
                e.kind = row == 0 ? 2 : (row < 3 ? 1 : 0);
                e.hp = e.kind == 2 ? 2 : 1;
                e.state = kEnter;
                e.delay = (idx++) * BMO_GAL_ENTER_STAGGER;
                e.from_left = (col & 1) == 0;
                e.x = e.y = -50;
            }
        }
        attack_t_ = 2.0f + n * BMO_GAL_ENTER_STAGGER + BMO_GAL_ENTER_TIME;
    }

    // Рой после смерти большого босса: половина обычного строя (14 мух), вылетают из места гибели босса
    void SpawnSwarm(float cx, float cy) {
        int idx = 0;
        for (int row = 1; row <= 2; row++) {
            for (int col = 0; col < 7; col++) {
                Enemy* slot = nullptr;
                for (auto& e : en_) {
                    if (!e.alive) {
                        slot = &e;
                        break;
                    }
                }
                if (slot == nullptr) return;
                Enemy& e = *slot;
                e = Enemy();
                e.alive = true;
                e.row = row;
                e.col = col;
                e.xoff = kCellW / 2.0f;  // 7 мух в ряду — строй сдвинут на полклетки, чтобы быть по центру
                e.kind = row == 1 ? 1 : 0;
                e.hp = 1;
                e.state = kEnter;
                e.delay = (idx++) * 0.05f;
                e.from_left = (col & 1) == 0;
                e.has_start = true;
                e.sx0 = cx - kFlyW / 2.0f;
                e.sy0 = cy - kFlyH / 2.0f;
                e.x = e.sx0;
                e.y = e.sy0;
            }
        }
        attack_t_ = 2.0f + 14 * 0.05f + BMO_GAL_ENTER_TIME;
    }

    float AttackInterval() const {
        return std::max(BMO_GAL_ATTACK_MIN, BMO_GAL_ATTACK_EVERY - BMO_GAL_ATTACK_STEP * (level_ - 1));
    }

    void SlotPos(const Enemy& e, float* sx, float* sy) const {
        float sway = std::sin(sway_phase_) * BMO_GAL_SWAY_AMP;
        *sx = kGridX0 + e.xoff + e.col * kCellW + kCellW / 2.0f - EnW(e) / 2.0f + sway;
        *sy = (float)(kGridY0 + e.row * kCellH + (e.kind == 2 ? 0 : 2));
    }

    static bool FireKey(uint8_t k) { return (k & (kKeyOk | kKeyUp | kKeyBack)) != 0; }

    void Update(float dt, uint8_t pressed, uint8_t held) {
        anim_t_ += dt;
        state_t_ += dt;
        UpdateStars(dt);
        switch (state_) {
            case kTitle:
                if (FireKey(pressed)) {
                    NewGame();
                }
                return;
            case kGameOver:
                over_t_ += dt;
                if (over_t_ * 1000.0f > BMO_GAL_RESTART_DELAY_MS && FireKey(pressed)) {
                    NewGame();
                    h_.Sfx(kSfxStart);
                }
                UpdateBullets(dt);
                UpdateItems(dt);
                UpdateExplosions(dt);
                UpdateEnemies(dt);
                return;
            case kPlaying:
                break;
        }
        float lv = (float)(level_ - 1);
        sway_phase_ += (BMO_GAL_SWAY_SPEED + 0.05f * std::min(lv, 8.0f)) * dt;
        if (banner_t_ > 0) {
            banner_t_ -= dt;
        }
        UpdatePlayer(dt, pressed, held);
        UpdateBullets(dt);
        UpdateItems(dt);
        UpdateEnemies(dt);
        UpdateExplosions(dt);
        Collide();
        AttackLogic(dt);
        if (AliveEnemies() == 0 && state_ == kPlaying) {
            if (clear_t_ == 0) {
                clear_t_ = 0.9f;
            }
            clear_t_ -= dt;
            if (clear_t_ <= 0) {
                level_++;
                h_.Sfx(kSfxLevelUp);
                StartWave();
            }
        }
    }

    void UpdateStars(float dt) {
        for (auto& s : st_) {
            s.y += s.v * dt;
            if (s.y >= 240) {
                s.y = 0;
                s.x = (float)(h_.Rand() % 320);
            }
        }
    }

    void UpdatePlayer(float dt, uint8_t pressed, uint8_t held) {
        if (!ship_alive_) {
            respawn_t_ -= dt;
            if (respawn_t_ <= 0) {
                if (lives_ > 0) {
                    lives_--;
                    ship_alive_ = true;
                    inv_t_ = 2.0f;
                    ship_x_ = (320 - kShipW) / 2.0f;
                } else {
                    EndGame();
                }
            }
            return;
        }
        float dx = 0;
        if (held & kKeyLeft) dx -= 1;
        if (held & kKeyRight) dx += 1;
        ship_x_ = std::max(4.0f, std::min(320.0f - kShipW - 4.0f, ship_x_ + dx * BMO_GAL_SHIP_SPEED * dt));
        if (inv_t_ > 0) inv_t_ -= dt;
        if (fire_cd_ > 0) fire_cd_ -= dt;
        if ((FireKey(pressed) || FireKey(held)) && fire_cd_ <= 0) {
            bool dbl = up_dbl_ && (shot_n_ & 1);  // двойной выстрел — через раз
            int need = dbl ? 2 : 1;
            int used = 0, free_slots = 0;
            for (auto& q : pb_) {
                used += q.used ? 1 : 0;
                free_slots += q.used ? 0 : 1;
            }
            int cap = BMO_GAL_MAX_BULLETS + (up_dbl_ ? 1 : 0);
            if (used + need <= cap && free_slots >= need) {
                float cx = ship_x_ + kShipW / 2.0f;
                int made = 0;
                for (auto& b : pb_) {
                    if (made >= need) break;
                    if (!b.used) {
                        b.used = true;
                        b.dmg = up_dmg_ ? 2 : 1;
                        b.x = dbl ? cx - 1 + (made == 0 ? -5.0f : 5.0f) : cx - 1;
                        b.y = (float)kShipY - 4;
                        made++;
                    }
                }
                shot_n_++;
                fire_cd_ = BMO_GAL_FIRE_COOLDOWN;
                h_.Sfx(kSfxShoot);
            }
        }
    }

    void EndGame() {
        state_ = kGameOver;
        over_t_ = 0;
        if (score_ > hi_) {
            hi_ = score_;
            h_.SetHi(1, hi_);
        }
        h_.Sfx(kSfxDie);
    }

    void UpdateBullets(float dt) {
        for (auto& b : pb_) {
            if (b.used) {
                b.y -= BMO_GAL_BULLET_SPEED * dt;
                if (b.y < -8) b.used = false;
            }
        }
        for (auto& b : eb_) {
            if (b.used) {
                b.y += ebullet_v_ * dt;
                if (b.y > 242) b.used = false;
            }
        }
    }

    void UpdateItems(float dt) {
        for (auto& i : items_) {
            if (i.used) {
                i.y += BMO_GAL_ITEM_SPEED * dt;
                if (i.y > 242) i.used = false;
            }
        }
    }

    void DropItem(int type, float x, float y) {
        for (auto& i : items_) {
            if (!i.used) {
                i.used = true;
                i.type = type;
                i.x = std::max(4.0f, std::min(320.0f - kItemSize - 4.0f, x));
                i.y = y;
                return;
            }
        }
    }

    void TakeItem(const Item& it) {
        h_.Sfx(kSfxLevelUp);
        if (it.type == 0) {
            if (lives_ < BMO_GAL_LIVES) {
                lives_++;
            } else {
                score_ = std::min(score_ + BMO_GAL_PACK_BONUS, 999999);  // жизней уже полно — очки
            }
        } else if (it.type == 1) {
            if (up_dmg_) score_ = std::min(score_ + BMO_GAL_PACK_BONUS, 999999);
            up_dmg_ = true;
        } else {
            if (up_dbl_) score_ = std::min(score_ + BMO_GAL_PACK_BONUS, 999999);
            up_dbl_ = true;
        }
    }

    void UpdateExplosions(float dt) {
        for (auto& e : ex_) {
            if (e.used) {
                e.t += dt;
                if (e.t > 0.42f) e.used = false;
            }
        }
    }

    void AddExplosion(int cx, int cy, int big) {
        for (auto& e : ex_) {
            if (!e.used) {
                e = Expl{true, 0, cx, cy, big};
                return;
            }
        }
    }

    void FireEnemyBullet(float cx, float y) {
        for (auto& b : eb_) {
            if (!b.used) {
                b.used = true;
                b.x = cx;
                b.y = y;
                return;
            }
        }
    }

    void UpdateEnemies(float dt) {
        for (auto& e : en_) {
            if (!e.alive) continue;
            if (e.kind == 3) {
                UpdateBigBoss(e, dt);
                continue;
            }
            float sx, sy;
            SlotPos(e, &sx, &sy);
            switch (e.state) {
                case kEnter: {
                    if (e.delay > 0) {
                        e.delay -= dt;
                        break;
                    }
                    e.t += dt / BMO_GAL_ENTER_TIME;
                    if (e.t >= 1.0f) {
                        e.state = kForm;
                        e.x = sx;
                        e.y = sy;
                        break;
                    }
                    // кривая: сверху сбоку -> широкая дуга -> своё место
                    float p0x = e.from_left ? -24.0f : 344.0f, p0y = -20.0f;
                    float p1x = e.from_left ? 250.0f : 70.0f, p1y = 160.0f;
                    if (e.has_start) {  // рой из босса: веером в стороны, потом в строй
                        p0x = e.sx0;
                        p0y = e.sy0;
                        p1x = e.from_left ? 30.0f : 290.0f;
                        p1y = 120.0f;
                    }
                    float u = e.t, v = 1.0f - u;
                    e.x = v * v * p0x + 2 * v * u * p1x + u * u * sx;
                    e.y = v * v * p0y + 2 * v * u * p1y + u * u * sy;
                    break;
                }
                case kForm:
                    e.x = sx;
                    e.y = sy;
                    break;
                case kDive: {
                    e.t += dt;
                    e.y += dive_v_ * dt;
                    // летит в точку, где корабль был в момент старта пике (S-образная дуга, у цели выпрямляется)
                    float span = std::max(1.0f, (float)kShipY - e.y0);
                    float p = std::max(0.0f, std::min(1.0f, (e.y - e.y0) / span));
                    float wob = e.dir * 46.0f * std::sin(2.2f * e.t) * (1.0f - p);
                    e.x = std::max(-8.0f, std::min(320.0f - EnW(e) + 8.0f, e.x0 + (e.tx - e.x0) * p + wob));
                    if (!e.temp && level_ >= 2 && e.shots < (level_ >= 4 ? 2 : 1) && e.y > 45.0f + e.shots * 70.0f && e.y < 175 &&
                        state_ == kPlaying) {
                        e.shots++;
                        FireEnemyBullet(e.x + EnW(e) / 2.0f, e.y + EnH(e));
                    }
                    if (e.y > 246 && e.temp) {
                        e.alive = false;  // маленькая муха из босса улетела вниз
                        break;
                    }
                    if (e.y > 246) {
                        e.state = kReturn;
                        e.y = -24;
                        e.x = sx;
                    }
                    break;
                }
                case kReturn:
                    e.y += 120.0f * dt;
                    e.x = sx;
                    if (e.y >= sy) {
                        e.y = sy;
                        e.state = kForm;
                    }
                    break;
            }
        }
    }

    void UpdateBigBoss(Enemy& e, float dt) {
        if (e.flash > 0) e.flash -= dt;
        if (e.state == kEnter) {
            e.t += dt / 1.6f;
            float u = std::min(1.0f, e.t);
            float ease = 1.0f - (1.0f - u) * (1.0f - u);
            e.x = (320 - kBigW) / 2.0f;
            e.y = -kBigH + (46.0f + kBigH) * ease;
            if (e.t >= 1.0f) e.state = kForm;
            return;
        }
        boss_phase_ += (0.65f + 0.03f * (float)(level_ / BMO_GAL_BOSS_EVERY)) * dt;
        e.x = (320 - kBigW) / 2.0f + std::sin(boss_phase_) * 100.0f;
        e.y = 46.0f + std::sin(boss_phase_ * 2.3f) * 4.0f;
        // выпускает маленьких: они пикируют в точку, где сейчас корабль
        if (!ship_alive_) return;
        mini_t_ -= dt;
        int minis = 0;
        for (const auto& m : en_) {
            if (m.alive && m.temp) minis++;
        }
        if (mini_t_ <= 0 && minis < attack_n_ + 1) {
            mini_t_ = std::max(0.9f, BMO_GAL_BOSS_MINI_EVERY - 0.1f * (float)(level_ / BMO_GAL_BOSS_EVERY));
            for (auto& m : en_) {
                if (!m.alive) {
                    m = Enemy();
                    m.alive = true;
                    m.temp = true;
                    m.kind = (h_.Rand() & 1) ? 1 : 0;
                    m.hp = 1;
                    m.state = kDive;
                    m.x = e.x + kBigW / 2.0f - kFlyW / 2.0f;
                    m.y = e.y + kBigH - 8;
                    m.x0 = m.x;
                    m.y0 = m.y;
                    m.tx = std::max(-8.0f, std::min(320.0f - kFlyW + 8.0f, ship_cx() - kFlyW / 2.0f));
                    m.dir = (m.tx > m.x) ? -1.0f : 1.0f;
                    break;
                }
            }
        }
    }

    void AttackLogic(float dt) {
        for (const auto& e : en_) {
            if (e.alive && e.kind == 3) {
                return;  // идёт бой с большим боссом: обычных атак строя нет
            }
        }
        for (const auto& e : en_) {
            if (e.alive && e.state == kEnter) {
                return;  // ещё летят в строй — без атак
            }
        }
        attack_t_ -= dt;
        if (attack_t_ > 0 || !ship_alive_) {
            return;
        }
        attack_t_ = AttackInterval() * (0.75f + Rand01() * 0.5f);
        for (int k = 0; k < attack_n_; k++) {
            int cand[kMaxEn], nc = 0;
            for (int i = 0; i < kMaxEn; i++) {
                if (en_[i].alive && en_[i].state == kForm) cand[nc++] = i;
            }
            if (nc == 0) return;
            Enemy& e = en_[cand[h_.Rand() % nc]];
            e.state = kDive;
            e.t = 0;
            e.x0 = e.x;
            e.y0 = e.y;
            e.tx = std::max(-8.0f, std::min(320.0f - EnW(e) + 8.0f, ship_cx() - EnW(e) / 2.0f));
            e.shots = 0;
            e.dir = (e.tx > e.x) ? -1.0f : 1.0f;  // дуга сначала уходит от цели, потом сворачивает к ней
        }
    }

    static bool Overlap(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh) {
        return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
    }

    void Collide() {
        // выстрелы игрока -> мухи
        for (auto& b : pb_) {
            if (!b.used) continue;
            for (auto& e : en_) {
                if (!e.alive || !Visible(e)) continue;
                if (Overlap(b.x, b.y, 2, 7, e.x + 1, e.y + 1, (float)EnW(e) - 2, (float)EnH(e) - 2)) {
                    b.used = false;
                    e.hp = std::max(0, e.hp - b.dmg);
                    if (e.hp > 0) {
                        e.hit = true;
                        e.flash = 0.08f;
                        h_.Sfx(kSfxEnemyHit);
                    } else {
                        KillEnemy(e, true);
                    }
                    break;
                }
            }
        }
        if (!ship_alive_) {
            return;
        }
        for (auto& it : items_) {
            if (it.used && Overlap(it.x, it.y, kItemSize, kItemSize, ship_x_, (float)kShipY, kShipW, kShipH)) {
                it.used = false;
                TakeItem(it);
            }
        }
        bool vulnerable = inv_t_ <= 0;
        float sx = ship_x_ + 3, sy = (float)kShipY + 2, sw = 9, sh = 13;
        if (vulnerable) {
            for (auto& b : eb_) {
                if (b.used && Overlap(b.x - 1, b.y, 3, 7, sx, sy, sw, sh)) {
                    b.used = false;
                    KillShip();
                    return;
                }
            }
            for (auto& e : en_) {
                if (e.alive && Visible(e) && e.state != kEnter &&
                    Overlap(e.x + 2, e.y + 2, (float)EnW(e) - 4, (float)EnH(e) - 4, sx, sy, sw, sh)) {
                    if (e.kind != 3) KillEnemy(e, false);
                    KillShip();
                    return;
                }
            }
        }
    }

    void KillEnemy(Enemy& victim, bool scored) {
        const Enemy e = victim;  // копия: слот victim может сразу занять рой
        victim.alive = false;
        AddExplosion((int)(e.x + EnW(e) / 2), (int)(e.y + EnH(e) / 2), e.kind >= 2 ? 1 : 0);
        if (e.kind == 3) {
            // большой босс: несколько взрывов, рой вылетает из места гибели
            AddExplosion((int)e.x + 6, (int)e.y + 8, 1);
            AddExplosion((int)e.x + kBigW - 6, (int)e.y + kBigH - 6, 1);
            AddExplosion((int)e.x + kBigW - 8, (int)e.y + 6, 0);
            SpawnSwarm(e.x + kBigW / 2.0f, e.y + kBigH / 2.0f);
            h_.Sfx(kSfxLevelUp);
        }
        if (scored) {
            int pts = e.kind == 3 ? BMO_GAL_BOSS_POINTS * (level_ / BMO_GAL_BOSS_EVERY)
                                  : (e.kind == 2 ? 150 : (e.kind == 1 ? 80 : 50));
            if (e.state == kDive || e.state == kReturn) pts *= 2;
            score_ = std::min(score_ + pts, 999999);
            if (score_ > hi_) {
                // рекорд показывается сразу, в память пишется по окончании игры
            }
            h_.Sfx(kSfxEnemyHit);
            if (AliveEnemies() == 0) {
                // последняя муха волны: награды (каждая независимо)
                float cx = e.x + EnW(e) / 2.0f - kItemSize / 2.0f, cy = e.y;
                bool pack = (int)(h_.Rand() % 100) < BMO_GAL_DROP_CHANCE;
                bool upg = (int)(h_.Rand() % 100) < BMO_GAL_UPGRADE_CHANCE;
                if (pack) DropItem(0, cx - (upg ? 8.0f : 0.0f), cy);
                if (upg) DropItem(1 + (int)(h_.Rand() & 1), cx + (pack ? 8.0f : 0.0f), cy);
            }
        }
    }

    void KillShip() {
        if (BMO_GAL_UPGRADE_LOST_ON_DEATH) {
            up_dmg_ = up_dbl_ = false;
        }
        ship_alive_ = false;
        respawn_t_ = 1.4f;
        AddExplosion((int)(ship_x_ + kShipW / 2), kShipY + kShipH / 2, 1);
        h_.Sfx(kSfxPlayerHit);
    }

    // ---------------- рисование ----------------

    // стадия повреждения большого босса: 0 зелёный, 1 фиолетовый (<=50%), 2 красный (<=25%)
    int BossStage(const Enemy& e) const {
        if (e.kind != 3) return 0;
        if (e.hp * 4 <= boss_hp_max_) return 2;
        if (e.hp * 2 <= boss_hp_max_) return 1;
        return 0;
    }

    void ExplRect(const Expl& e, Rect* r) const {
        int rad = e.big ? 12 : 9;
        *r = Rect{e.cx - rad, e.cy - rad, e.cx + rad + 1, e.cy + rad + 1};
    }

    void BuildAndRender() {
        using namespace bmo;
        tr_.Begin();
        if (state_ != kTitle) {
            // корабль
            bool blink = inv_t_ > 0 && ((int)(inv_t_ * 12.0f) & 1);
            if (ship_alive_ && !blink) {
                tr_.Set(kSlotShip, MakeRect((int)ship_x_, kShipY, kShipW, kShipH), 1);
            }
            for (int i = 0; i < kMaxPB; i++) {
                if (pb_[i].used) tr_.Set(kSlotPB + i, MakeRect((int)pb_[i].x - 1, (int)pb_[i].y, 4, 8), (uint32_t)pb_[i].dmg);
            }
            for (int i = 0; i < kMaxEB; i++) {
                if (eb_[i].used) tr_.Set(kSlotEB + i, MakeRect((int)eb_[i].x - 1, (int)eb_[i].y, 3, 7), 1);
            }
            for (int i = 0; i < kMaxEx; i++) {
                if (ex_[i].used) {
                    Rect r;
                    ExplRect(ex_[i], &r);
                    tr_.Set(kSlotEx + i, r, (uint32_t)(ex_[i].t * 15.0f) + 1);
                }
            }
            for (int i = 0; i < kMaxItems; i++) {
                if (items_[i].used) {
                    tr_.Set(kSlotItem + i, MakeRect((int)items_[i].x, (int)items_[i].y, kItemSize, kItemSize),
                            (uint32_t)items_[i].type + 1);
                }
            }
            if (BossAlive() && BossHp() > 0) {
                tr_.Set(kSlotBar, MakeRect(60, 15, 200, 5), (uint32_t)BossHp() + 1);
            }
            tr_.Set(kSlotUpg, MakeRect(206, kHudY, 44, 8), (uint32_t)((up_dmg_ ? 1 : 0) | (up_dbl_ ? 2 : 0)) + 1);
            int wing = (int)(anim_t_ * 4.0f) & 1;
            for (int i = 0; i < kMaxEn; i++) {
                const Enemy& e = en_[i];
                if (e.alive && Visible(e)) {
                    tr_.Set(kSlotEn + i, MakeRect((int)e.x, (int)e.y, EnW(e), EnH(e)),
                            (uint32_t)(wing | (e.kind << 1) | ((e.hit ? 1 : 0) << 4) | (BossStage(e) << 5) |
                                       ((e.flash > 0 ? 1 : 0) << 8)));
                }
            }
        }
        for (int i = 0; i < kStars; i++) {
            tr_.Set(kSlotStar + i, MakeRect((int)st_[i].x, (int)st_[i].y, st_[i].size, st_[i].size), st_[i].shade);
        }
        // HUD
        tr_.Set(kSlotScore, MakeRect(4, kHudY, 80, 8), (uint32_t)score_ + 1);
        tr_.Set(kSlotHi, MakeRect(118, kHudY, 80, 8), (uint32_t)std::max(hi_, score_) + 1);
        if (state_ != kTitle) {
            tr_.Set(kSlotLives, MakeRect(320 - 5 * 17 - 2, 1, 5 * 17, 16), (uint32_t)lives_ + 1);
        }
        // надписи
        BannerText();
        if (banner_line1_[0]) {
            tr_.Set(kSlotBan1, MakeRect((320 - TextW(banner_line1_, 2)) / 2, 118, TextW(banner_line1_, 2), 14),
                    (uint32_t)banner_key1_);
        }
        if (banner_line2_[0] && banner_on2_) {
            tr_.Set(kSlotBan2, MakeRect((320 - TextW(banner_line2_, 1)) / 2, 142, TextW(banner_line2_, 1), 7), 1);
        }

        int n = tr_.Collect(rects_, 256);
        n = MergeRects(rects_, n);
        rend_.Render(rects_, n, [this](Canvas& c) { DrawScene(c); });
        tr_.Commit();
    }

    char banner_line1_[24] = "";
    char banner_line2_[24] = "";
    int banner_key1_ = 0;
    bool banner_on2_ = false;
    uint16_t banner_col_ = 0;

    void BannerText() {
        banner_line1_[0] = banner_line2_[0] = 0;
        banner_on2_ = false;
        bool blink = ((int)(anim_t_ * 2.0f) & 1) == 0;
        if (state_ == kTitle) {
            strcpy(banner_line1_, "FLY SHOOTER");
            strcpy(banner_line2_, "PRESS FIRE");
            banner_key1_ = 1;
            banner_col_ = bmo::Hex(0xFFD23C);
            banner_on2_ = blink;
        } else if (state_ == kGameOver) {
            strcpy(banner_line1_, "GAME OVER");
            banner_key1_ = 2;
            banner_col_ = bmo::Hex(0xFF4040);
            if (over_t_ * 1000.0f > BMO_GAL_RESTART_DELAY_MS) {
                strcpy(banner_line2_, "PRESS FIRE");
                banner_on2_ = blink;
            }
        } else if (banner_t_ > 0) {
            if (IsBossLevel()) {
                snprintf(banner_line1_, sizeof(banner_line1_), "BOSS WAVE");
                banner_key1_ = 300 + level_;
                banner_col_ = bmo::Hex(0xFF4040);
            } else {
                snprintf(banner_line1_, sizeof(banner_line1_), "WAVE %d", level_);
                banner_key1_ = 100 + level_;
                banner_col_ = bmo::Hex(0x4FE8E0);
            }
        }
    }

    void DrawExplosion(bmo::Canvas& c, const Expl& e) {
        using bmo::Hex;
        int f = std::min(5, (int)(e.t * 15.0f));
        float scale = e.big ? 1.3f : 1.0f;
        if (f < 4) {
            // вспышка -> оранжевое кольцо
            int rad = e.big ? 12 : 9;
            for (int dy = -rad; dy <= rad; dy++) {
                for (int dx = -rad; dx <= rad; dx++) {
                    float d2 = (float)(dx * dx + dy * dy) / (scale * scale);
                    uint16_t col = 0;
                    if (f < 2) {
                        float r = 3.0f + f * 3.0f;
                        if (d2 <= r * r) col = f == 0 ? Hex(0xFFFFFF) : Hex(0xFFE060);
                    } else {
                        float in = f * 1.6f, out = in + 3.4f;
                        if (d2 >= in * in && d2 <= out * out) col = Hex(0xFF8C1E);
                    }
                    if (col) c.Pixel(e.cx + dx, e.cy + dy, col);
                }
            }
        } else {
            // разлетающиеся искры: 8 точек по кругу
            static const int kDir[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
            float r = (f == 4 ? 7.0f : 10.0f) * scale;
            for (int i = 0; i < 8; i++) {
                float k = (kDir[i][0] != 0 && kDir[i][1] != 0) ? 0.72f : 1.0f;
                int x = e.cx + (int)(kDir[i][0] * r * k), y = e.cy + (int)(kDir[i][1] * r * k);
                c.Fill(x, y, 2, 2, f == 4 ? Hex(0xFF6A1E) : Hex(0xC02818));
            }
        }
    }

    void DrawItem(bmo::Canvas& c, const Item& it) {
        using bmo::Hex;
        int x = (int)it.x, y = (int)it.y;
        if (it.type == 0) {  // аптечка: белый квадрат с красным крестом
            c.Fill(x, y, kItemSize, kItemSize, Hex(0xFFFFFF));
            c.Fill(x + 4, y + 2, 3, 7, Hex(0xE02828));
            c.Fill(x + 2, y + 4, 7, 3, Hex(0xE02828));
        } else if (it.type == 1) {  // урон x2: оранжевый
            c.Fill(x, y, kItemSize, kItemSize, Hex(0xFF8A1E));
            DrawText(c, x, y + 2, "X2", 1, Hex(0x201000));
        } else {  // двойной выстрел: синий с двумя белыми полосками
            c.Fill(x, y, kItemSize, kItemSize, Hex(0x3A6CF0));
            c.Fill(x + 3, y + 2, 2, 7, Hex(0xFFFFFF));
            c.Fill(x + 6, y + 2, 2, 7, Hex(0xFFFFFF));
        }
    }

    void DrawNumber(bmo::Canvas& c, int x, int y, int value, int digits, uint16_t col) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%0*d", digits, value);
        DrawText(c, x, y, buf, 1, col);
    }

    void DrawScene(bmo::Canvas& c) {
        using namespace bmo;
        c.FillAll(Hex(0x000008));
        // звёзды
        static const uint16_t kStarCol[4] = {Hex(0x303060), Hex(0x505090), Hex(0x8080C0), Hex(0xE0E0FF)};
        for (const auto& s : st_) {
            c.Fill((int)s.x, (int)s.y, s.size, s.size, kStarCol[s.shade]);
        }
        if (state_ != kTitle) {
            int wing = (int)(anim_t_ * 4.0f) & 1;
            for (const auto& e : en_) {
                if (!e.alive || !Visible(e)) continue;
                if (!c.Touches(MakeRect((int)e.x, (int)e.y, EnW(e), EnH(e)))) continue;
                const uint16_t* p;
                const Img* im;
                if (e.kind == 3) {
                    int st = BossStage(e);
                    p = e.flash > 0 ? pal_flash_ : (st == 0 ? pal_green_ : (st == 1 ? pal_purple_ : pal_red_));
                    im = wing ? &img_big_b_ : &img_big_a_;
                } else {
                    p = e.kind == 2 ? (e.hit ? pal_purple_ : pal_green_) : (e.kind == 1 ? pal_red_ : pal_purple_);
                    im = e.kind == 2 ? (wing ? &img_boss_b_ : &img_boss_a_) : (wing ? &img_fly_b_ : &img_fly_a_);
                }
                c.Blit(*im, (int)e.x, (int)e.y, p);
            }
            for (const auto& b : pb_) {
                if (!b.used) continue;
                if (b.dmg > 1) {  // усиленный выстрел: толще, оранжевый, с белой сердцевиной
                    c.Fill((int)b.x - 1, (int)b.y, 4, 8, Hex(0xFF8A1E));
                    c.Fill((int)b.x, (int)b.y, 2, 8, Hex(0xFFE070));
                    c.Fill((int)b.x, (int)b.y, 2, 2, Hex(0xFFFFFF));
                } else {
                    c.Fill((int)b.x, (int)b.y, 2, 7, Hex(0xFFF2A0));
                    c.Fill((int)b.x, (int)b.y, 2, 2, Hex(0xFFFFFF));
                }
            }
            for (const auto& it : items_) {
                if (it.used) DrawItem(c, it);
            }
            for (const auto& b : eb_) {
                if (b.used) {
                    c.Fill((int)b.x - 1, (int)b.y, 3, 7, Hex(0xFF7A20));
                    c.Fill((int)b.x, (int)b.y + 1, 1, 5, Hex(0xFFE070));
                }
            }
            bool blink = inv_t_ > 0 && ((int)(inv_t_ * 12.0f) & 1);
            if (ship_alive_ && !blink) {
                c.Blit(img_ship_, (int)ship_x_, kShipY, pal_ship_);
            }
            for (const auto& e : ex_) {
                if (e.used) DrawExplosion(c, e);
            }
            // запасные корабли (справа вверху)
            for (int i = 0; i < lives_ && i < 5; i++) {
                c.Blit(img_ship_, 320 - 17 * (i + 1), 1, pal_ship_);
            }
        }
        // счёт: SCORE 000000     HI 000000
        if (c.Touches(MakeRect(4, kHudY, 80, 8))) {
            DrawText(c, 4, kHudY, "SCORE", 1, Hex(0xE04040));
            DrawNumber(c, 38, kHudY, score_, 6, Hex(0xFFFFFF));
        }
        if (c.Touches(MakeRect(118, kHudY, 80, 8))) {
            DrawText(c, 118, kHudY, "HI", 1, Hex(0xE04040));
            DrawNumber(c, 134, kHudY, std::max(hi_, score_), 6, Hex(0xFFFFFF));
        }
        if (state_ != kTitle && BossAlive() && c.Touches(MakeRect(60, 15, 200, 5))) {
            int hp = BossHp();
            c.Fill(60, 15, 200, 5, Hex(0x401010));
            int w = std::max(1, 198 * hp / std::max(1, boss_hp_max_));
            c.Fill(61, 16, w, 3, hp * 4 <= boss_hp_max_ ? Hex(0xFF4040) : (hp * 2 <= boss_hp_max_ ? Hex(0xC050F0) : Hex(0x40E070)));
        }
        if (state_ != kTitle && c.Touches(MakeRect(206, kHudY, 44, 8))) {
            if (up_dmg_) DrawText(c, 206, kHudY, "X2", 1, Hex(0xFF8A1E));
            if (up_dbl_) DrawText(c, 224, kHudY, "DBL", 1, Hex(0x5C8CFF));
        }
        if (banner_line1_[0]) {
            DrawText(c, (320 - TextW(banner_line1_, 2)) / 2, 118, banner_line1_, 2, banner_col_);
        }
        if (banner_line2_[0] && banner_on2_) {
            DrawText(c, (320 - TextW(banner_line2_, 1)) / 2, 142, banner_line2_, 1, Hex(0xFFFFFF));
        }
    }
};
