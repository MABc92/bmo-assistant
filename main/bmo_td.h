// BMO: «Защита базы» (Tower Defense). Сетка 20x13 клеток по 16 пикселей, враги идут по дорожке от входа
// (слева) к базе (справа), игрок ставит башни на свободные клетки и улучшает их за золото от убитых врагов.
// Каждый уровень — новая случайная карта (bmo_td_map.h), но одинаковой сложности; враги с уровнем крепче.
// Волны: BMO_TD_WAVES на уровень. Если хоть один враг дошёл до базы — уровень проигран: тратится «шанс»
// и уровень начинается заново на той же карте. Кончились шансы — откат к последнему чекпоинту (5, 10, 15...).
// После пройденного уровня с некоторым шансом дают +1 шанс.
//
// Управление: крестовина — курсор; треугольник (OK) — на пустой клетке меню построек, на башне — улучшить/продать;
// красная — на карте: позвать следующую волну сразу, в меню: назад; зелёная — выход (прогресс сохраняется
// при старте каждого уровня). Пока открыто меню, игра стоит на паузе.
//
// Игра не знает про ESP-IDF и работает через BmoGameHost (поэтому её проверяют на Mac). Настройки — bmo_games_config.h.
// Сохранение кампании — одно число через host.GetHi/SetHi(2): уровень | шансы | зерно карт.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "bmo_game_host.h"
#include "bmo_games_config.h"
#include "bmo_gfx.h"
#include "bmo_pixfont.h"
#include "bmo_td_map.h"

class BmoTd {
public:
    explicit BmoTd(BmoGameHost& host) : h_(host) {}

    void Run() {
        using namespace bmo;
        if (!rend_.Init([this](const uint16_t* b, int x0, int y0, int x1, int y1) { h_.Present(b, x0, y0, x1, y1); })) {
            return;
        }
        LoadSave();
        state_ = kTitle;
        title_sel_ = has_save_ ? 0 : 1;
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
    enum State { kTitle, kPlay, kWon, kLost };
    bmo::Renderer& renderer() { return rend_; }
    State state() const { return state_; }
    int level() const { return level_; }
    int wave() const { return wave_; }
    int gold() const { return gold_; }
    int chances() const { return chances_; }
    bool prep() const { return phase_ == kPrep; }
    int prep_left() const { return (int)prep_t_; }
    int towers_count() const {
        int k = 0;
        for (const auto& t : tw_) k += t.used ? 1 : 0;
        return k;
    }
    int enemies_alive() const {
        int k = 0;
        for (const auto& e : en_) k += e.alive ? 1 : 0;
        return k;
    }
    const BmoTdMap& map() const { return map_; }
    int cursor_x() const { return cur_x_; }
    int cursor_y() const { return cur_y_; }
    static constexpr int kTowerTypes = 6;
    static int Unlocked(int level);
    // Бот: поставить башню / улучшить / продать напрямую (минуя меню). true — получилось.
    bool BotBuild(int type, int cx, int cy) { return Build(type, cx, cy); }
    bool BotUpgrade(int cx, int cy) {
        int i = TowerAt(cx, cy);
        return i >= 0 && Upgrade(i);
    }
    int BotTowerAt(int cx, int cy) const { return TowerAt(cx, cy); }
    int BotTowerLevel(int i) const { return tw_[i].lvl; }
    static int BotCost(int type) { return Def(type).cost; }
    static int BotUpgradeCost(int type, int lvl) { return lvl >= 2 ? 0 : Def(type).upg[lvl]; }
    static float BotRange(int type, int lvl) { return Def(type).range[lvl]; }
    static const auto& BotDefOf(int type) { return Def(type); }
    void BotCallWave() { CallWave(); }
    void BotStartNewGame() { NewGame(); }
    void BotAcceptBanner() { AdvanceFromBanner(); }
    void BotSetLevel(int level, int chances = BMO_TD_START_CHANCES) {
        level_ = level;
        chances_ = chances;
        if (campaign_seed_ == 0) campaign_seed_ = 1;
        StartLevel();
    }
    int BotEnemyHpAt(int level, int wave, int type) const { return (int)std::lround(EnemyHp(type, level, wave)); }

private:
    using Rect = bmo::Rect;
    static constexpr int kCell = 16;
    static constexpr int kCols = BmoTdMap::kCols;
    static constexpr int kRows = BmoTdMap::kRows;
    static constexpr int kGridY = 16;           // сетка лежит между верхней и нижней полосой
    static constexpr int kBottomY = kGridY + kRows * kCell;  // 224
    static constexpr int kMaxEn = 40;
    static constexpr int kMaxTw = 64;
    static constexpr int kMaxProj = 24;
    static constexpr int kMaxFx = 10;
    static constexpr int kMaxSpawn = 48;
    static constexpr int kBuildRowH = 14;  // строка меню построек (со значком башни)
    enum Phase { kPrep, kActive, kFinal };  // kPrep — отсчёт до следующей волны (прошлая ещё может идти), kFinal — последняя волна выпущена
    enum Menu { kMenuNone, kMenuBuild, kMenuTower };
    enum {
        kSlotEn = 0, kSlotProj = 40, kSlotFx = 64, kSlotTw = 74, kSlotCursor = 138, kSlotRange = 139,
        kSlotTop = 140, kSlotBottom = 141, kSlotPanel = 142, kSlotBanner = 143, kSlotTitleMenu = 144,
        kSlotBolt = 146, kSlots = 152
    };
    enum { kTGun = 0, kTCannon = 1, kTFrost = 2, kTSniper = 3, kTFlame = 4, kTTesla = 5 };
    static constexpr int kMaxBolt = 6;
    static constexpr float kChainRadius = 1.8f;   // клеток: на сколько далеко прыгает молния
    static constexpr float kChainFalloff = 0.7f;  // каждый прыжок бьёт слабее

    // ---------- справочники ----------
    struct TowerDef {
        const char* name;
        int cost;
        int upg[2];        // цена улучшения до 2-го и до 3-го уровня
        float dmg[3];
        float range[3];    // клеток
        float cd[3];       // пауза между выстрелами, с
        float splash[3];   // радиус взрыва, клеток (0 — выстрел в одну цель)
        uint32_t col;
        int unlock;        // с какого уровня башня доступна
        float bullet_speed;  // пикс/с
        float fx[3];       // сила особого эффекта: замедление (доля), огонь (урон/с), молния (число прыжков)
        float fx_t;        // длительность эффекта, с
        uint8_t pref;      // кого выбирает: 0 — ближнего к базе, 1 — самого крепкого
        const char* info;  // подсказка в меню построек
        const char* perk;  // что даёт 3-й уровень
    };
    static const TowerDef& Def(int t) {
        static const TowerDef kDefs[kTowerTypes] = {
            {"GUN", 30, {30, 55}, {3, 5, 7}, {2.4f, 2.8f, 3.2f}, {0.40f, 0.32f, 0.25f}, {0, 0, 0}, 0x5AA9E6, 1, 260.0f,
             {0, 0, 0}, 0, 0, "FAST SHOTS AT ONE FOE", "LV3: TWO TARGETS"},
            {"CANNON", 60, {50, 85}, {14, 24, 36}, {3.0f, 3.4f, 3.8f}, {1.5f, 1.4f, 1.2f}, {0.9f, 1.1f, 1.4f}, 0xE6A15A, 1,
             150.0f, {0, 0, 0}, 0, 0, "SLOW BLAST HITS A CROWD", "LV3: BIG BLAST"},
            {"FROST", 45, {40, 70}, {2, 3, 4}, {2.4f, 2.7f, 3.0f}, {0.70f, 0.60f, 0.50f}, {0.5f, 0.7f, 0.9f}, 0x7FD8FF, 2,
             200.0f, {0.25f, 0.35f, 0.45f}, 2.0f, 0, "SLOWS FOES DOWN", "LV3: SLOW 45%"},
            {"SNIPER", 80, {60, 100}, {35, 65, 110}, {5.0f, 5.8f, 6.6f}, {2.2f, 2.0f, 1.8f}, {0, 0, 0}, 0xB5E65A, 3, 520.0f,
             {0, 0, 0}, 0, 1, "LONG RANGE, HITS THE TOUGHEST", "LV3: HUGE DAMAGE"},
            {"FLAME", 70, {55, 90}, {2, 3, 5}, {2.0f, 2.3f, 2.6f}, {0.80f, 0.70f, 0.60f}, {0.6f, 0.7f, 0.8f}, 0xFF6A3C, 4,
             170.0f, {6, 11, 18}, 3.0f, 0, "SETS A GROUP ON FIRE", "LV3: HOT FLAMES"},
            {"TESLA", 100, {80, 130}, {10, 16, 24}, {2.6f, 3.0f, 3.4f}, {1.10f, 1.00f, 0.90f}, {0, 0, 0}, 0xB48CFF, 5, 0.0f,
             {2, 3, 4}, 0, 0, "LIGHTNING JUMPS TO FOES", "LV3: FOUR JUMPS"},
        };
        return kDefs[t];
    }
    struct EnemyDef {
        float hp, speed;  // speed — клеток в секунду
        int reward;
        int r;            // радиус рисунка
        float gap;        // пауза после выхода, с
        uint32_t col;
    };
    static const EnemyDef& EDef(int t) {
        static const EnemyDef k[4] = {
            {10, 1.3f, 4, 5, 0.9f, 0xE0525C},   // 0 обычный
            {6, 2.4f, 3, 4, 0.55f, 0xF2D14B},   // 1 бегун
            {45, 0.8f, 12, 6, 1.5f, 0xA070E0},  // 2 танк
            {500, 0.6f, 80, 10, 2.0f, 0xC02030} // 3 босс
        };
        return k[t];
    }
    static float EnemyHp(int type, int level, int wave) {
        float mul = 1.0f + BMO_TD_HP_PER_LEVEL * (float)(level - 1) + BMO_TD_HP_PER_WAVE * (float)(wave - 1);
        return EDef(type).hp * mul * BMO_TD_HP_SCALE;
    }

    // ---------- объекты ----------
    struct Enemy {
        bool alive = false;
        uint8_t type = 0;
        uint32_t uid = 0;
        float pos = -1.0f;  // позиция вдоль дорожки в клетках (-1 — ещё за левым краем)
        float hp = 1, maxhp = 1;
        float flash = 0;
        int reward = 0;
        float slow_t = 0, slow_k = 0;     // замедление: сколько ещё, на какую долю
        float burn_t = 0, burn_dps = 0;   // горение: сколько ещё, урон в секунду
    };
    struct Tower {
        bool used = false;
        uint8_t type = 0, lvl = 0, cx = 0, cy = 0, angle = 0;
        float cd = 0;
        int invested = 0;
    };
    struct Proj {
        bool used = false;
        uint8_t kind = 0;
        float x = 0, y = 0, tx = 0, ty = 0, dmg = 0, splash = 0, speed = 0;
        float fx_a = 0, fx_t = 0;  // особый эффект попадания (см. TowerDef::fx)
        int target = -1;
        uint32_t uid = 0;
    };
    struct Fx {
        bool used = false;
        uint8_t kind = 0;  // 0 взрыв, 2 мороз, 4 огонь
        float t = 0, life = 0.3f;
        int x = 0, y = 0, r = 8;
    };
    struct Bolt {  // молния Теслы: короткая вспышка между двумя точками
        bool used = false;
        float t = 0, life = 0.14f;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    };

    // ---------- состояние ----------
    BmoGameHost& h_;
    bmo::Renderer rend_;
    bmo::Tracker<kSlots> tr_;
    Rect rects_[256];
    BmoTdMap map_;
    State state_ = kTitle;
    Phase phase_ = kPrep;
    Menu menu_ = kMenuNone;
    int menu_sel_ = 0;
    bool sell_confirm_ = false;
    float deny_t_ = 0;
    int title_sel_ = 0;
    bool new_confirm_ = false;
    bool has_save_ = false;
    int level_ = 1, wave_ = 0, gold_ = 0, chances_ = BMO_TD_START_CHANCES;
    uint32_t campaign_seed_ = 1;
    float prep_t_ = 0, banner_t_ = 0, anim_t_ = 0, spawn_t_ = 0;
    int cur_x_ = kCols / 2, cur_y_ = kRows / 2;
    float rep_[4] = {0, 0, 0, 0};
    bool leaked_ = false;
    bool bonus_chance_ = false;
    bool rollback_ = false;
    int new_tower_ = -1;
    uint32_t uid_counter_ = 1;
    Enemy en_[kMaxEn];
    Tower tw_[kMaxTw];
    Proj pr_[kMaxProj];
    Fx fx_[kMaxFx];
    Bolt bolts_[kMaxBolt];
    float ex_[kMaxEn] = {}, ey_[kMaxEn] = {};
    uint8_t sq_[kMaxSpawn] = {};
    int sq_n_ = 0, sq_i_ = 0;
    // надписи по центру (баннер) и полосы HUD: пересобираются каждый кадр, ключ меняется при изменении текста
    char ban_[3][40] = {{0}, {0}, {0}};
    uint16_t ban_col_[3] = {0, 0, 0};
    int ban_n_ = 0;
    uint32_t ban_key_ = 0;
    Rect ban_rect_;
    char top_l_[16] = "";
    char top_m_[48] = "";
    char bot_[64] = "";

    static uint32_t Fnv(const char* s, uint32_t h = 2166136261u) {
        for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
        return h;
    }

    // ---------- сохранение ----------
    int Pack() const { return level_ | (chances_ << 10) | (int)(campaign_seed_ << 14); }
    void LoadSave() {
        int v = h_.GetHi(2);
        has_save_ = v > 0;
        if (has_save_) {
            level_ = std::max(1, v & 1023);
            chances_ = std::min(BMO_TD_MAX_CHANCES, (v >> 10) & 15);
            campaign_seed_ = (uint32_t)(v >> 14) & 0xFFFFu;
            if (campaign_seed_ == 0) campaign_seed_ = 1;
        }
    }
    void Save() { h_.SetHi(2, Pack()); has_save_ = true; }
    void NewGame() {
        level_ = 1;
        chances_ = BMO_TD_START_CHANCES;
        campaign_seed_ = (h_.Rand() & 0xFFFFu) | 1u;
        StartLevel();
    }

    uint32_t LevelSeed() const { return campaign_seed_ * 7919u + (uint32_t)level_ * 104729u; }

    static int CheckpointBelow(int level) {
        int every = BMO_TD_CHECKPOINT_EVERY;
        int t = (level % every == 0) ? level - every : (level / every) * every;
        return std::max(1, t);
    }

    // ---------- уровни ----------
    void StartLevel() {
        map_.Generate(LevelSeed());
        memset(en_, 0, sizeof(en_));
        memset(tw_, 0, sizeof(tw_));
        memset(pr_, 0, sizeof(pr_));
        memset(fx_, 0, sizeof(fx_));
        memset(bolts_, 0, sizeof(bolts_));
        gold_ = std::min(BMO_TD_START_GOLD_MAX, BMO_TD_START_GOLD + BMO_TD_START_GOLD_PER_LEVEL * (level_ - 1));
        wave_ = 0;
        phase_ = kPrep;
        prep_t_ = BMO_TD_PREP_FIRST_S;
        menu_ = kMenuNone;
        leaked_ = false;
        bonus_chance_ = false;
        sq_n_ = sq_i_ = 0;
        banner_t_ = 3.5f;
        // новая башня открылась именно на этом уровне?
        new_tower_ = -1;
        for (int t = 0; t < kTowerTypes; t++) {
            if (Def(t).unlock == level_ && level_ > 1) new_tower_ = t;
        }
        // курсор — в центр дорожки: сразу видно, где что
        cur_x_ = map_.px[map_.n / 2];
        cur_y_ = map_.py[map_.n / 2];
        state_ = kPlay;
        Save();
        tr_.ForceFull();
        h_.Sfx(kSfxStart);
    }

    void LevelWon() {
        level_ = std::min(level_ + 1, 999);
        bonus_chance_ = (int)(h_.Rand() % 100) < BMO_TD_BONUS_PERCENT && chances_ < BMO_TD_MAX_CHANCES;
        if (bonus_chance_) chances_++;
        Save();
        state_ = kWon;
        banner_t_ = 0;
        h_.Sfx(kSfxLevelUp);
    }

    // Враг дошёл до базы. Штраф применяем и сохраняем сразу, чтобы выходом из игры его нельзя было обойти
    void ApplyLoss() {
        rollback_ = chances_ == 0;
        if (rollback_) {
            level_ = CheckpointBelow(level_);
            chances_ = BMO_TD_START_CHANCES;
        } else {
            chances_--;
        }
        Save();
        state_ = kLost;
        banner_t_ = 0;
        menu_ = kMenuNone;
        h_.Sfx(kSfxPlayerHit);
    }

    void AdvanceFromBanner() {
        if (state_ == kWon || state_ == kLost) {
            StartLevel();
        }
    }

    // ---------- волны ----------
    void BuildWave() {
        int cnt = BMO_TD_WAVE_BASE + BMO_TD_WAVE_PER_WAVE * wave_ + (wave_ * wave_) / BMO_TD_WAVE_SQ_DIV + (level_ - 1) / 2;
        cnt = std::min(cnt, kMaxSpawn - 2);
        sq_n_ = 0;
        for (int i = 0; i < cnt; i++) {
            int r1 = (int)(h_.Rand() % 100), r2 = (int)(h_.Rand() % 100);
            uint8_t type = 0;
            if (wave_ >= 2 && r1 < 18 + wave_ * 4) type = 1;
            if (level_ >= 2 && wave_ >= 3 && r2 < 8 + wave_ * 3 + level_) type = 2;
            sq_[sq_n_++] = type;
        }
        if (level_ % BMO_TD_CHECKPOINT_EVERY == 0 && wave_ == BMO_TD_WAVES) {
            sq_[sq_n_++] = 3;  // босс — последним в последней волне боссового уровня
        }
        sq_i_ = 0;
        spawn_t_ = 0.2f;
    }

    void BeginWave() {
        wave_++;
        phase_ = kActive;
        BuildWave();
        h_.Sfx(kSfxStart);
    }

    void CallWave() {
        if (state_ == kPlay && phase_ == kPrep && menu_ == kMenuNone) {
            prep_t_ = 0;
        }
    }

    // Все враги волны вышли на дорожку: платим бонус и запускаем отсчёт до следующей (не дожидаясь, пока добьют)
    void WaveSpawned() {
        gold_ += BMO_TD_WAVE_BONUS_BASE + BMO_TD_WAVE_BONUS_PER_WAVE * wave_;
        h_.Sfx(kSfxLevelUp);
        if (wave_ >= BMO_TD_WAVES) {
            phase_ = kFinal;
        } else {
            phase_ = kPrep;
            prep_t_ = BMO_TD_PREP_BREAK_S;
        }
    }

    void SpawnOne(int type) {
        for (auto& e : en_) {
            if (!e.alive) {
                e.alive = true;
                e.type = (uint8_t)type;
                e.uid = uid_counter_++;
                e.pos = -1.0f;
                e.maxhp = e.hp = EnemyHp(type, level_, wave_);
                e.flash = 0;
                e.slow_t = e.slow_k = e.burn_t = e.burn_dps = 0;
                e.reward = std::max(1, (int)std::lround((float)EDef(type).reward * BMO_TD_REWARD_SCALE * (1.0f + 0.04f * (float)(level_ - 1))));
                return;
            }
        }
    }

    bool EnemySlotFree() const {
        for (const auto& e : en_) {
            if (!e.alive) return true;
        }
        return false;
    }

    // ---------- геометрия ----------
    void PathXY(float pos, float* x, float* y) const {
        int n = map_.n;
        float half = kCell / 2.0f;
        if (pos <= 0) {
            *x = map_.px[0] * kCell + half + pos * kCell;
            *y = kGridY + map_.py[0] * kCell + half;
            return;
        }
        if (pos >= (float)(n - 1)) {
            *x = map_.px[n - 1] * kCell + half;
            *y = kGridY + map_.py[n - 1] * kCell + half;
            return;
        }
        int i = (int)pos;
        float f = pos - (float)i;
        *x = ((float)map_.px[i] + (float)(map_.px[i + 1] - map_.px[i]) * f) * kCell + half;
        *y = kGridY + ((float)map_.py[i] + (float)(map_.py[i + 1] - map_.py[i]) * f) * kCell + half;
    }
    static float TowerCx(const Tower& t) { return (float)(t.cx * kCell + kCell / 2); }
    static float TowerCy(const Tower& t) { return (float)(kGridY + t.cy * kCell + kCell / 2); }

    int TowerAt(int cx, int cy) const {
        for (int i = 0; i < kMaxTw; i++) {
            if (tw_[i].used && tw_[i].cx == cx && tw_[i].cy == cy) return i;
        }
        return -1;
    }
    bool CanBuildAt(int cx, int cy) const {
        return cx >= 0 && cy >= 0 && cx < kCols && cy < kRows && !map_.cell[cy][cx] && TowerAt(cx, cy) < 0;
    }

    // ---------- действия игрока ----------
    bool Build(int type, int cx, int cy) {
        if (type < 0 || type >= kTowerTypes || Def(type).unlock > level_ || !CanBuildAt(cx, cy) || gold_ < Def(type).cost) {
            return false;
        }
        for (auto& t : tw_) {
            if (!t.used) {
                t = Tower();
                t.used = true;
                t.type = (uint8_t)type;
                t.cx = (uint8_t)cx;
                t.cy = (uint8_t)cy;
                t.angle = 0;
                t.invested = Def(type).cost;
                gold_ -= Def(type).cost;
                h_.Sfx(kSfxMilestone);
                return true;
            }
        }
        return false;
    }
    bool Upgrade(int i) {
        Tower& t = tw_[i];
        if (t.lvl >= 2) return false;
        int cost = Def(t.type).upg[t.lvl];
        if (gold_ < cost) return false;
        gold_ -= cost;
        t.invested += cost;
        t.lvl++;
        h_.Sfx(kSfxLevelUp);
        return true;
    }
    int SellValue(int i) const { return tw_[i].invested * BMO_TD_SELL_PERCENT / 100; }
    void Sell(int i) {
        gold_ += SellValue(i);
        tw_[i].used = false;
        h_.Sfx(kSfxMilestone);
    }

    int UnlockedCount() const {
        int k = 0;
        for (int t = 0; t < kTowerTypes; t++) k += Def(t).unlock <= level_ ? 1 : 0;
        return k;
    }

    void OpenMenu() {
        int ti = TowerAt(cur_x_, cur_y_);
        sell_confirm_ = false;
        menu_sel_ = 0;
        if (ti >= 0) {
            menu_ = kMenuTower;
        } else if (CanBuildAt(cur_x_, cur_y_)) {
            menu_ = kMenuBuild;
        }
    }

    void UpdateMenu(uint8_t pressed) {
        if (pressed & kKeyBack) {
            menu_ = kMenuNone;
            return;
        }
        int rows = menu_ == kMenuBuild ? UnlockedCount() : 2;
        if (pressed & kKeyUp) {
            menu_sel_ = (menu_sel_ + rows - 1) % rows;
            sell_confirm_ = false;
        }
        if (pressed & kKeyDown) {
            menu_sel_ = (menu_sel_ + 1) % rows;
            sell_confirm_ = false;
        }
        if (!(pressed & kKeyOk)) {
            return;
        }
        if (menu_ == kMenuBuild) {
            if (Build(menu_sel_, cur_x_, cur_y_)) {
                menu_ = kMenuNone;
            } else {
                deny_t_ = 0.35f;
                h_.Sfx(kSfxEnemyHit);
            }
            return;
        }
        int ti = TowerAt(cur_x_, cur_y_);
        if (ti < 0) {
            menu_ = kMenuNone;
            return;
        }
        if (menu_sel_ == 0) {
            if (!Upgrade(ti)) {
                deny_t_ = 0.35f;
                h_.Sfx(kSfxEnemyHit);
            }
        } else if (!sell_confirm_) {
            sell_confirm_ = true;
        } else {
            Sell(ti);
            menu_ = kMenuNone;
        }
    }

    void MoveCursor(float dt, uint8_t pressed, uint8_t held) {
        static const uint8_t keys[4] = {kKeyUp, kKeyDown, kKeyLeft, kKeyRight};
        static const int dxs[4] = {0, 0, -1, 1}, dys[4] = {-1, 1, 0, 0};
        for (int i = 0; i < 4; i++) {
            bool step = false;
            if (pressed & keys[i]) {
                step = true;
                rep_[i] = 0.28f;
            } else if (held & keys[i]) {
                rep_[i] -= dt;
                if (rep_[i] <= 0) {
                    step = true;
                    rep_[i] = 0.07f;
                }
            }
            if (step) {
                cur_x_ = std::clamp(cur_x_ + dxs[i], 0, kCols - 1);
                cur_y_ = std::clamp(cur_y_ + dys[i], 0, kRows - 1);
            }
        }
    }

    // ---------- обновление ----------
    void Update(float dt, uint8_t pressed, uint8_t held) {
        anim_t_ += dt;
        if (deny_t_ > 0) deny_t_ -= dt;
        switch (state_) {
            case kTitle:
                UpdateTitle(pressed);
                break;
            case kPlay:
                UpdatePlay(dt, pressed, held);
                break;
            case kWon:
            case kLost:
                banner_t_ += dt;
                for (auto& f : fx_) UpdateOneFx(f, dt);
                if ((pressed & kKeyOk) && banner_t_ > 0.8f) {
                    AdvanceFromBanner();
                }
                break;
        }
    }

    void UpdateTitle(uint8_t pressed) {
        if (has_save_ && (pressed & (kKeyUp | kKeyDown))) {
            title_sel_ = 1 - title_sel_;
            new_confirm_ = false;
        }
        if (pressed & kKeyOk) {
            if (has_save_ && title_sel_ == 0) {
                StartLevel();
            } else if (has_save_ && !new_confirm_) {
                new_confirm_ = true;  // сохранённая кампания будет стёрта — просим нажать ещё раз
            } else {
                NewGame();
            }
        }
    }

    void UpdatePlay(float dt, uint8_t pressed, uint8_t held) {
        if (banner_t_ > 0) {
            banner_t_ -= dt;
            if (pressed) banner_t_ = 0;
        }
        if (menu_ != kMenuNone) {
            UpdateMenu(pressed);
            return;  // пока открыто меню — игра на паузе
        }
        MoveCursor(dt, pressed, held);
        if (pressed & kKeyOk) OpenMenu();
        if (pressed & kKeyBack) CallWave();
        if (phase_ == kPrep) {
            prep_t_ -= dt;
            if (prep_t_ <= 0) BeginWave();
        } else if (phase_ == kActive) {
            SpawnTick(dt);
            if (sq_i_ >= sq_n_) WaveSpawned();
        } else if (enemies_alive() == 0) {
            LevelWon();  // последняя волна выпущена и добита
        }
        UpdateEnemies(dt);
        UpdateTowers(dt);
        UpdateProjectiles(dt);
        for (auto& f : fx_) UpdateOneFx(f, dt);
        for (auto& b : bolts_) {
            if (b.used && (b.t += dt) >= b.life) b.used = false;
        }
        if (leaked_ && state_ == kPlay) {
            ApplyLoss();
        }
    }

    void SpawnTick(float dt) {
        if (sq_i_ >= sq_n_) return;
        spawn_t_ -= dt;
        if (spawn_t_ <= 0 && EnemySlotFree()) {
            int type = sq_[sq_i_++];
            SpawnOne(type);
            spawn_t_ = EDef(type).gap;
        }
    }

    void UpdateEnemies(float dt) {
        for (int i = 0; i < kMaxEn; i++) {
            Enemy& e = en_[i];
            if (!e.alive) continue;
            float sp = EDef(e.type).speed;
            if (e.slow_t > 0) {
                e.slow_t -= dt;
                sp *= 1.0f - e.slow_k;
                if (e.slow_t <= 0) e.slow_k = 0;
            }
            if (e.burn_t > 0) {
                e.burn_t -= dt;
                Damage(i, e.burn_dps * dt, false);
                if (!e.alive) continue;
                if (e.burn_t <= 0) e.burn_dps = 0;
            }
            e.pos += sp * dt;
            if (e.flash > 0) e.flash -= dt;
            PathXY(e.pos, &ex_[i], &ey_[i]);
            if (e.pos >= (float)(map_.n - 1)) {
                leaked_ = true;
            }
        }
    }

    int FindTarget(const Tower& t, int skip) const {
        float cx = TowerCx(t), cy = TowerCy(t);
        float r = Def(t.type).range[t.lvl] * kCell;
        float best = -1e9f;
        int bi = -1;
        bool strongest = Def(t.type).pref == 1;
        for (int i = 0; i < kMaxEn; i++) {
            const Enemy& e = en_[i];
            if (!e.alive || i == skip || e.pos < 0) continue;
            float dx = ex_[i] - cx, dy = ey_[i] - cy;
            float score = strongest ? e.hp + e.pos * 0.001f : e.pos;
            if (dx * dx + dy * dy <= r * r && score > best) {
                best = score;
                bi = i;
            }
        }
        return bi;
    }

    static uint8_t AngleIdx(float dx, float dy) {
        float a = std::atan2(dy, dx) / 6.2831853f * 16.0f;
        int k = (int)std::lround(a);
        return (uint8_t)((k + 16) & 15);
    }

    void Fire(Tower& t, int target) {
        const TowerDef& d = Def(t.type);
        for (auto& p : pr_) {
            if (p.used) continue;
            float cx = TowerCx(t), cy = TowerCy(t);
            float dx = ex_[target] - cx, dy = ey_[target] - cy;
            t.angle = AngleIdx(dx, dy);
            float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1) len = 1;
            p.used = true;
            p.kind = t.type;
            p.x = cx + dx / len * 7.0f;
            p.y = cy + dy / len * 7.0f;
            p.target = target;
            p.uid = en_[target].uid;
            p.tx = ex_[target];
            p.ty = ey_[target];
            p.dmg = d.dmg[t.lvl];
            p.splash = d.splash[t.lvl] * kCell;
            p.speed = d.bullet_speed;
            p.fx_a = d.fx[t.lvl];
            p.fx_t = d.fx_t;
            h_.Sfx(kSfxShoot);
            return;
        }
    }

    void UpdateTowers(float dt) {
        for (auto& t : tw_) {
            if (!t.used) continue;
            t.cd -= dt;
            int target = FindTarget(t, -1);
            if (target < 0) continue;
            // башня поворачивается за целью даже на перезарядке
            t.angle = AngleIdx(ex_[target] - TowerCx(t), ey_[target] - TowerCy(t));
            if (t.cd > 0) continue;
            if (t.type == kTTesla) {
                Zap(t, target);
                t.cd = Def(t.type).cd[t.lvl];
                continue;
            }
            Fire(t, target);
            if (t.type == kTGun && t.lvl == 2) {  // пулемёт 3-го уровня: второй ствол бьёт по другой цели
                int t2 = FindTarget(t, target);
                if (t2 >= 0) {
                    uint8_t keep = t.angle;
                    Fire(t, t2);
                    t.angle = keep;
                }
            }
            t.cd = Def(t.type).cd[t.lvl];
        }
    }

    void Damage(int i, float dmg, bool flash = true) {
        Enemy& e = en_[i];
        if (!e.alive) return;
        e.hp -= dmg;
        if (flash) e.flash = 0.07f;
        if (e.hp <= 0) {
            e.alive = false;
            gold_ += e.reward;
            AddFx((int)ex_[i], (int)ey_[i], 7, 0.22f);
            h_.Sfx(kSfxEnemyHit);
        }
    }

    // Особый эффект попаданий: мороз замедляет (босс — вдвое слабее), огонь поджигает (сильнейший огонь заменяет слабый)
    void ApplyEffect(int i, int kind, float a, float t) {
        Enemy& e = en_[i];
        if (!e.alive || a <= 0) return;
        if (kind == kTFrost) {
            float k = e.type == 3 ? a * 0.5f : a;
            if (e.slow_t <= 0 || k >= e.slow_k) e.slow_k = k;
            e.slow_t = t;
        } else if (kind == kTFlame) {
            if (e.burn_t <= 0 || a >= e.burn_dps) e.burn_dps = a;
            e.burn_t = t;
        }
    }

    void AddBolt(float x0, float y0, float x1, float y1) {
        for (auto& b : bolts_) {
            if (!b.used) {
                b.used = true;
                b.t = 0;
                b.life = 0.14f;
                b.x0 = (int)x0;
                b.y0 = (int)y0;
                b.x1 = (int)x1;
                b.y1 = (int)y1;
                return;
            }
        }
    }

    // Тесла: мгновенный удар по цели и прыжки на ближайших врагов вокруг (каждый следующий слабее)
    void Zap(Tower& t, int target) {
        const TowerDef& d = Def(t.type);
        bool hit[kMaxEn] = {};
        float x = TowerCx(t), y = TowerCy(t);
        float dmg = d.dmg[t.lvl];
        int jumps = (int)d.fx[t.lvl];
        int cur = target;
        float reach = kChainRadius * (float)kCell;
        for (int n = 0; n <= jumps && cur >= 0; n++) {
            AddBolt(x, y, ex_[cur], ey_[cur]);
            hit[cur] = true;
            x = ex_[cur];
            y = ey_[cur];
            Damage(cur, dmg);
            dmg *= kChainFalloff;
            int next = -1;
            float bd = reach * reach;
            for (int i = 0; i < kMaxEn; i++) {
                if (!en_[i].alive || hit[i] || en_[i].pos < 0) continue;
                float dx = ex_[i] - x, dy = ey_[i] - y;
                float dd = dx * dx + dy * dy;
                if (dd <= bd) {
                    bd = dd;
                    next = i;
                }
            }
            cur = next;
        }
        h_.Sfx(kSfxShoot);
    }

    void AddFx(int x, int y, int r, float life, uint8_t kind = 0) {
        for (auto& f : fx_) {
            if (!f.used) {
                f.kind = kind;
                f.used = true;
                f.t = 0;
                f.life = life;
                f.x = x;
                f.y = y;
                f.r = r;
                return;
            }
        }
    }

    static void UpdateOneFx(Fx& f, float dt) {
        if (!f.used) return;
        f.t += dt;
        if (f.t >= f.life) f.used = false;
    }

    void UpdateProjectiles(float dt) {
        for (auto& p : pr_) {
            if (!p.used) continue;
            if (p.target >= 0 && en_[p.target].alive && en_[p.target].uid == p.uid) {
                p.tx = ex_[p.target];
                p.ty = ey_[p.target];
            }
            float dx = p.tx - p.x, dy = p.ty - p.y;
            float d = std::sqrt(dx * dx + dy * dy);
            float step = p.speed * dt;
            if (d <= step + 2.0f) {
                p.used = false;
                if (p.splash > 0) {
                    for (int i = 0; i < kMaxEn; i++) {
                        if (!en_[i].alive) continue;
                        float ddx = ex_[i] - p.tx, ddy = ey_[i] - p.ty;
                        if (ddx * ddx + ddy * ddy <= p.splash * p.splash) {
                            Damage(i, p.dmg);
                            ApplyEffect(i, p.kind, p.fx_a, p.fx_t);
                        }
                    }
                    AddFx((int)p.tx, (int)p.ty, (int)p.splash, 0.25f, p.kind == kTFrost || p.kind == kTFlame ? p.kind : 0);
                } else if (p.target >= 0 && en_[p.target].alive && en_[p.target].uid == p.uid) {
                    Damage(p.target, p.dmg);
                    ApplyEffect(p.target, p.kind, p.fx_a, p.fx_t);
                }
            } else {
                p.x += dx / d * step;
                p.y += dy / d * step;
            }
        }
    }

    // ================= рисование =================
    static uint16_t Col(uint32_t c) { return bmo::Hex(c); }

    static void Disc(bmo::Canvas& c, int cx, int cy, int r, uint16_t col) {
        for (int dy = -r; dy <= r; dy++) {
            int w = (int)(std::sqrt((float)(r * r - dy * dy)) + 0.5f);
            c.Fill(cx - w, cy + dy, 2 * w + 1, 1, col);
        }
    }

    void DrawTile(bmo::Canvas& c, int col, int row) {
        int x = col * kCell, y = kGridY + row * kCell;
        if (map_.cell[row][col]) {
            c.Fill(x, y, kCell, kCell, Col(0x56677A));
            c.Fill(x + 1, y + 1, kCell - 2, kCell - 2, Col(0x6F8399));
            bool start = (row == map_.py[0] && col == map_.px[0]);
            bool base = (row == map_.py[map_.n - 1] && col == map_.px[map_.n - 1]);
            if (start) {
                c.Fill(x + 4, y + 4, 8, 8, Col(0x2E8B57));
                c.Fill(x + 6, y + 6, 4, 4, Col(0x7CFFB2));
            }
            if (base) {
                c.Fill(x + 1, y + 1, kCell - 2, kCell - 2, Col(0xC96A2B));
                c.Fill(x + 3, y + 7, 10, 6, Col(0xF2C14E));
                c.Fill(x + 7, y + 3, 2, 5, Col(0xFFFFFF));
                c.Fill(x + 9, y + 3, 4, 3, Col(0xE04040));
            }
        } else {
            c.Fill(x, y, kCell, kCell, Col(0x1B2733));
            c.Fill(x + 1, y + 1, kCell - 2, kCell - 2, Col(0x243343));
        }
    }

    void DrawTerrain(bmo::Canvas& c) {
        const Rect& r = c.region();
        int c0 = std::max(0, r.x0 / kCell), c1 = std::min(kCols - 1, (r.x1 - 1) / kCell);
        int r0 = std::max(0, (r.y0 - kGridY) / kCell), r1 = std::min(kRows - 1, (r.y1 - 1 - kGridY) / kCell);
        if (r.y1 <= kGridY || r.y0 >= kBottomY) return;
        for (int row = r0; row <= r1; row++) {
            for (int col = c0; col <= c1; col++) DrawTile(c, col, row);
        }
    }

    static void Line(bmo::Canvas& c, int x0, int y0, float dx, float dy, int len, int th, uint16_t col) {
        for (int i = 0; i <= len; i++) {
            int x = x0 + (int)std::lround(dx * (float)i), y = y0 + (int)std::lround(dy * (float)i);
            c.Fill(x - th / 2, y - th / 2, th, th, col);
        }
    }

    // Прямоугольник в «башенных» координатах: u — вперёд (куда смотрит ствол), v — вбок, начало — в центре (cx,cy).
    // Рисуется обратным отображением, поэтому при любом повороте без дыр.
    static void RotRect(bmo::Canvas& c, float cx, float cy, float ca, float sa, float u0, float u1, float v0, float v1,
                        uint16_t col) {
        float m = std::max(std::max(std::fabs(u0), std::fabs(u1)), std::max(std::fabs(v0), std::fabs(v1))) * 1.42f + 1.0f;
        int x0 = (int)std::floor(cx - m), x1 = (int)std::ceil(cx + m);
        int y0 = (int)std::floor(cy - m), y1 = (int)std::ceil(cy + m);
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
                float u = dx * ca + dy * sa, v = -dx * sa + dy * ca;
                if (u >= u0 && u < u1 && v >= v0 && v < v1) c.Pixel(x, y, col);
            }
        }
    }

    // Рисунок башни с центром (cx,cy). scale < 1 — уменьшенный значок (для меню). Уровень виден по рисунку:
    // у пулемёта на каждом уровне на ствол больше, у пушки растёт ствол, появляются щитки и красная полоса.
    static void DrawTowerArt(bmo::Canvas& c, float cx, float cy, int type, int lvl, int angle_idx, float sc) {
        float a = (float)angle_idx * 6.2831853f / 16.0f;
        float ca = std::cos(a), sa = std::sin(a);
        int icx = (int)std::lround(cx), icy = (int)std::lround(cy);
        int half = std::max(3, (int)std::lround(7.0f * sc));
        const uint16_t dark = Col(0x0E151C);
        // основание (неподвижная плита) с болтами по углам
        c.Fill(icx - half, icy - half, 2 * half, 2 * half, dark);
        static const uint32_t kPlate[kTowerTypes] = {0x34495E, 0x4D3B2B, 0x2A4A5E, 0x2F3B2A, 0x4A2A22, 0x2E2A4A};
        c.Fill(icx - half + 1, icy - half + 1, 2 * half - 2, 2 * half - 2, Col(kPlate[type]));
        uint16_t bolt = Col(0x8FA3B8);
        c.Pixel(icx - half + 1, icy - half + 1, bolt);
        c.Pixel(icx + half - 2, icy - half + 1, bolt);
        c.Pixel(icx - half + 1, icy + half - 2, bolt);
        c.Pixel(icx + half - 2, icy + half - 2, bolt);
        auto R = [&](float u0, float u1, float v0, float v1, uint16_t col) {
            RotRect(c, cx, cy, ca, sa, u0 * sc, u1 * sc, v0 * sc, v1 * sc, col);
        };
        if (type == kTGun) {
            // пулемёт: коробка с лентой сзади, корпус, стволы (1, 2 или 3)
            R(-6.5f, -2.5f, -2.5f, 2.5f, dark);
            R(-6.0f, -3.0f, -2.0f, 2.0f, Col(0x3F86C4));
            R(-4.0f, 4.0f, -4.0f, 4.0f, dark);
            R(-3.0f, 3.0f, -3.0f, 3.0f, Col(0x7FB6E6));
            R(-2.0f, 1.0f, -1.0f, 1.0f, Col(0xBFE0F8));
            static const float kVOff[3][3] = {{0.0f, 0.0f, 0.0f}, {-1.7f, 1.7f, 0.0f}, {-2.7f, 0.0f, 2.7f}};
            int nb = lvl + 1;
            float w = nb == 1 ? 1.2f : (nb == 2 ? 0.95f : 0.8f);
            for (int i = 0; i < nb; i++) {
                float v = kVOff[lvl][i];
                R(2.5f, 8.0f, v - w - 0.4f, v + w + 0.4f, dark);
                R(2.5f, 8.0f, v - w, v + w, Col(0xDDE8F2));
                R(7.0f, 8.0f, v - w, v + w, Col(0xFFFFFF));
            }
        } else if (type == kTCannon) {
            // пушка: круглая башенка и поверх неё толстый ствол с кольцами (сталь; 2-й уровень — оранжевое кольцо,
            // 3-й — ещё красное и шире)
            float len = lvl == 0 ? 7.5f : 8.0f;
            float wid = lvl == 0 ? 1.8f : (lvl == 1 ? 2.2f : 2.7f);
            int r1 = std::max(2, (int)std::lround(5.0f * sc)), r2 = std::max(1, (int)std::lround(4.0f * sc));
            Disc(c, icx, icy, r1, dark);
            Disc(c, icx, icy, r2, Col(0xC98A44));
            c.Pixel(icx - 2, icy - 2, Col(0xF2C58A));
            R(3.0f, len + 0.5f, -wid - 0.9f, wid + 0.9f, dark);   // тёмный контур только вне купола
            R(0.0f, len - 0.4f, -wid, wid, Col(0xA9B6C2));
            R(len - 2.2f, len + 0.5f, -wid - 0.9f, wid + 0.9f, dark);
            R(len - 2.0f, len, -wid - 0.1f, wid + 0.1f, Col(0x5C6670));
            if (lvl >= 1) R(2.4f, 3.8f, -wid, wid, Col(0xE6A15A));
            if (lvl >= 2) R(4.4f, 5.6f, -wid, wid, Col(0xE04040));
        } else if (type == kTFrost) {
            // мороз: ледяной купол и излучатель; на 2-м уровне ледяные осколки по углам, на 3-м — «снежинка» вокруг
            int r1 = std::max(2, (int)std::lround(5.0f * sc)), r2 = std::max(1, (int)std::lround(4.0f * sc));
            Disc(c, icx, icy, r1, dark);
            Disc(c, icx, icy, r2, Col(0x5FB8E8));
            Disc(c, icx, icy, std::max(1, r2 / 2), Col(0xE8FAFF));
            R(2.0f, 7.5f, -1.9f, 1.9f, dark);
            R(2.0f, 7.0f, -1.3f, 1.3f, Col(0xBFEFFF));
            R(6.0f, 7.5f, -1.3f, 1.3f, Col(0xFFFFFF));
            if (lvl >= 1) {
                uint16_t ice = Col(0xBFEFFF);
                c.Fill(icx - half + 1, icy - half + 1, 2, 2, ice);
                c.Fill(icx + half - 3, icy - half + 1, 2, 2, ice);
                c.Fill(icx - half + 1, icy + half - 3, 2, 2, ice);
                c.Fill(icx + half - 3, icy + half - 3, 2, 2, ice);
            }
            if (lvl >= 2) {
                uint16_t sn = Col(0xFFFFFF);
                int d = std::max(3, (int)std::lround(6.0f * sc));
                c.Pixel(icx - d, icy, sn);
                c.Pixel(icx + d, icy, sn);
                c.Pixel(icx, icy - d, sn);
                c.Pixel(icx, icy + d, sn);
            }
        } else if (type == kTSniper) {
            // снайпер: длинный тонкий ствол, оптика сбоку, приклад; на 2-м уровне дульный тормоз, на 3-м красная полоса
            float len = lvl == 0 ? 8.5f : (lvl == 1 ? 9.0f : 9.5f);
            R(-6.5f, -1.5f, -2.3f, 2.3f, dark);          // приклад
            R(-6.0f, -2.0f, -1.8f, 1.8f, Col(0x8A5A32));
            R(-2.0f, 3.0f, -2.6f, 2.6f, dark);           // ствольная коробка
            R(-1.5f, 2.5f, -2.1f, 2.1f, Col(0x6E8F4A));
            R(2.0f, len + 0.5f, -1.3f, 1.3f, dark);      // ствол
            R(2.0f, len, -0.8f, 0.8f, Col(0xDDE8F2));
            R(-1.0f, 3.5f, 2.2f, 4.2f, dark);            // оптика
            R(-0.5f, 3.0f, 2.6f, 3.8f, Col(0x4A5560));
            R(2.2f, 3.0f, 2.8f, 3.6f, Col(0x7CFFF0));
            if (lvl >= 1) R(len - 1.5f, len + 0.5f, -2.0f, 2.0f, Col(0x9AA6B2));
            if (lvl >= 2) R(3.6f, 4.8f, -0.9f, 0.9f, Col(0xE04040));
        } else if (type == kTFlame) {
            // огнемёт: баллоны с горючим сзади, широкое сопло с огоньком; уровень — число баллонов и красное кольцо
            int tanks = lvl + 1;
            for (int i = 0; i < tanks; i++) {
                float v = tanks == 1 ? 0.0f : (tanks == 2 ? (i == 0 ? -2.6f : 2.6f) : (i - 1) * 3.0f);
                R(-6.5f, -1.5f, v - 1.5f, v + 1.5f, dark);
                R(-6.0f, -2.0f, v - 1.0f, v + 1.0f, Col(i == 1 ? 0xE04A2E : 0xC8402A));
                R(-5.5f, -4.0f, v - 0.5f, v + 0.1f, Col(0xF2A58A));
            }
            R(-2.0f, 2.5f, -3.0f, 3.0f, dark);
            R(-1.5f, 2.0f, -2.5f, 2.5f, Col(0x6B6F75));
            R(2.0f, 6.5f, -2.4f, 2.4f, dark);
            R(2.0f, 6.0f, -1.8f, 1.8f, Col(0x8A8F96));
            R(5.4f, 7.5f, -1.4f, 1.4f, Col(0xFF8A2A));
            R(6.6f, 8.0f, -0.7f, 0.7f, Col(0xFFE066));
            if (lvl >= 2) R(3.4f, 4.4f, -2.4f, 2.4f, Col(0xE04040));
        } else {
            // тесла: катушка и две (потом три) вилки с искрами; на 3-м уровне вокруг светящиеся точки
            int r1 = std::max(2, (int)std::lround(5.0f * sc)), r2 = std::max(1, (int)std::lround(4.0f * sc));
            Disc(c, icx, icy, r1, dark);
            Disc(c, icx, icy, r2, Col(0x5A46C8));
            Disc(c, icx, icy, std::max(1, r2 / 2), Col(0xD8CCFF));
            int prongs = lvl >= 1 ? 3 : 2;
            for (int i = 0; i < prongs; i++) {
                float v = prongs == 2 ? (i == 0 ? -2.8f : 2.8f) : (i - 1) * 3.2f;
                R(1.0f, 6.0f, v - 0.9f, v + 0.9f, dark);
                R(1.0f, 5.5f, v - 0.5f, v + 0.5f, Col(0xA89CF0));
                R(5.0f, 7.0f, v - 1.1f, v + 1.1f, Col(0xF4EEFF));
            }
            if (lvl >= 2) {
                uint16_t glow = Col(0xE6DCFF);
                int d = std::max(3, (int)std::lround(6.0f * sc));
                c.Pixel(icx - d, icy - d, glow);
                c.Pixel(icx + d, icy - d, glow);
                c.Pixel(icx - d, icy + d, glow);
                c.Pixel(icx + d, icy + d, glow);
            }
        }
    }

    void DrawTower(bmo::Canvas& c, const Tower& t) {
        int px = t.cx * kCell, py = kGridY + t.cy * kCell;
        DrawTowerArt(c, (float)px + 8.0f, (float)py + 8.0f, t.type, t.lvl, t.angle, 1.0f);
        for (int i = 0; i <= t.lvl; i++) {  // жёлтые точки уровня в углу
            c.Fill(px + 2 + i * 3, py + 13, 2, 2, Col(0xFFD23C));
        }
    }

    void DrawEnemy(bmo::Canvas& c, int i) {
        const Enemy& e = en_[i];
        const EnemyDef& d = EDef(e.type);
        int cx = (int)ex_[i], cy = (int)ey_[i];
        uint16_t col = e.flash > 0 ? Col(0xFFFFFF) : Col(d.col);
        uint16_t dark = Col(0x1A0F14);
        if (e.slow_t > 0) Disc(c, cx, cy, d.r + 1, Col(0x9AE0FF));  // замедлен — голубой ободок
        if (e.burn_t > 0) {                                        // горит — оранжевые языки сверху
            Disc(c, cx, cy, d.r + (e.slow_t > 0 ? 0 : 1), Col(0xFF8A2A));
            c.Fill(cx - 1, cy - d.r - 2, 2, 2, Col(0xFFE066));
        }
        switch (e.type) {
            case 0:
                Disc(c, cx, cy, d.r, col);
                c.Fill(cx - 2, cy - 1, 1, 2, dark);
                c.Fill(cx + 2, cy - 1, 1, 2, dark);
                break;
            case 1:
                Disc(c, cx, cy, d.r, col);
                c.Fill(cx - 1, cy - 3, 2, 6, Col(0xFFF7C2));
                break;
            case 2:
                c.Fill(cx - d.r, cy - d.r, 2 * d.r, 2 * d.r, dark);
                c.Fill(cx - d.r + 1, cy - d.r + 1, 2 * d.r - 2, 2 * d.r - 2, col);
                c.Fill(cx - 2, cy - 2, 4, 4, dark);
                break;
            default:
                Disc(c, cx, cy, d.r, dark);
                Disc(c, cx, cy, d.r - 1, col);
                Disc(c, cx, cy, 5, Col(0xFF6070));
                c.Fill(cx - 4, cy - 2, 3, 3, dark);
                c.Fill(cx + 2, cy - 2, 3, 3, dark);
                break;
        }
        if (e.hp < e.maxhp) {
            int w = 2 * d.r + 2;
            int fill = std::max(1, (int)((float)(w - 2) * e.hp / e.maxhp));
            int by = cy - d.r - 4;
            c.Fill(cx - d.r - 1, by, w, 3, dark);
            c.Fill(cx - d.r, by + 1, fill, 1, e.hp * 3 < e.maxhp ? Col(0xFF5050) : Col(0x50E070));
        }
    }

    static Rect EnemyRect(const Enemy& e, float x, float y) {
        int r = EDef(e.type).r + 2;
        return Rect{(int)x - r, (int)y - r - 4, (int)x + r + 1, (int)y + r + 1};
    }

    static void Seg(bmo::Canvas& c, int x0, int y0, int x1, int y1, int th, uint16_t col) {
        int n = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
        if (n == 0) n = 1;
        for (int i = 0; i <= n; i++) {
            int x = x0 + (x1 - x0) * i / n, y = y0 + (y1 - y0) * i / n;
            c.Fill(x - th / 2, y - th / 2, th, th, col);
        }
    }

    // Молния: ломаная из двух отрезков, толстое свечение и тонкая белая жила
    static void DrawBolt(bmo::Canvas& c, const Bolt& b) {
        int mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2;
        int dx = b.x1 - b.x0, dy = b.y1 - b.y0;
        int jag = (((b.x1 * 7 + b.y1 * 13 + (int)(b.t * 100.0f)) & 1) ? 1 : -1) * 3;
        int len = std::max(1, (int)std::sqrt((float)(dx * dx + dy * dy)));
        mx += -dy * jag / len;
        my += dx * jag / len;
        Seg(c, b.x0, b.y0, mx, my, 3, Col(0x8A6CFF));
        Seg(c, mx, my, b.x1, b.y1, 3, Col(0x8A6CFF));
        Seg(c, b.x0, b.y0, mx, my, 1, Col(0xFFFFFF));
        Seg(c, mx, my, b.x1, b.y1, 1, Col(0xFFFFFF));
    }

    void DrawFx(bmo::Canvas& c, const Fx& f) {
        float k = f.t / f.life;
        int r = (int)((float)f.r * (0.45f + 0.55f * k));
        if (f.kind == kTFrost) {
            Disc(c, f.x, f.y, r, Col(k < 0.5f ? 0x9AE0FF : 0x4F8FB8));
            if (k < 0.7f) Disc(c, f.x, f.y, std::max(1, r * 2 / 3), Col(0xE8FAFF));
            return;
        }
        if (f.kind == kTFlame) {
            Disc(c, f.x, f.y, r, Col(k < 0.5f ? 0xFF7A2A : 0xB03A1A));
            if (k < 0.7f) Disc(c, f.x, f.y, std::max(1, r * 2 / 3), Col(0xFFE066));
            return;
        }
        Disc(c, f.x, f.y, r, Col(k < 0.5f ? 0xFFB347 : 0xC96A2B));
        if (k < 0.7f) Disc(c, f.x, f.y, std::max(1, r * 2 / 3), Col(0xFFE9A0));
    }

    void DrawRange(bmo::Canvas& c) {
        int rpx;
        float cx, cy;
        if (!RangeInfo(&cx, &cy, &rpx)) return;
        if (!c.Touches(bmo::MakeRect((int)cx - rpx - 1, (int)cy - rpx - 1, 2 * rpx + 3, 2 * rpx + 3))) return;
        int steps = std::max(24, rpx * 2);
        for (int i = 0; i < steps; i++) {
            float a = (float)i * 6.2831853f / (float)steps;
            c.Pixel((int)std::lround(cx + std::cos(a) * (float)rpx), (int)std::lround(cy + std::sin(a) * (float)rpx),
                    Col(0xA9C7E8));
        }
    }

    // Круг дальности: у башни под курсором или у выбранной в меню постройки
    bool RangeInfo(float* cx, float* cy, int* rpx) const {
        if (state_ != kPlay) return false;
        *cx = (float)(cur_x_ * kCell + kCell / 2);
        *cy = (float)(kGridY + cur_y_ * kCell + kCell / 2);
        int ti = TowerAt(cur_x_, cur_y_);
        if (menu_ == kMenuBuild) {
            *rpx = (int)std::lround(Def(menu_sel_).range[0] * kCell);
            return true;
        }
        if (ti >= 0) {
            *rpx = (int)std::lround(Def(tw_[ti].type).range[tw_[ti].lvl] * kCell);
            return true;
        }
        return false;
    }

    static void DrawBox(bmo::Canvas& c, const Rect& r, uint16_t fill, uint16_t border) {
        c.Fill(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, border);
        c.Fill(r.x0 + 1, r.y0 + 1, r.x1 - r.x0 - 2, r.y1 - r.y0 - 2, fill);
    }

    // --------- меню построек / башни ---------
    Rect PanelRect() const {
        int rows = menu_ == kMenuBuild ? UnlockedCount() : 2;
        int h = 14 + (menu_ == kMenuBuild ? rows * kBuildRowH + 26 : rows * 12 + 24);
        int w = 212;
        int cy_px = kGridY + cur_y_ * kCell;
        int top_y = kGridY + 6, bot_y = kBottomY - 6 - h;
        // не закрываем клетку под курсором: если снизу мешает — панель вверху, и наоборот
        int y0 = (cy_px + kCell <= bot_y) ? bot_y : ((cy_px >= top_y + h) ? top_y : bot_y);
        int x0 = (320 - w) / 2;
        return Rect{x0, y0, x0 + w, y0 + h};
    }

    static void StatLine(char* buf, size_t n, int type, int lvl) {
        const TowerDef& d = Def(type);
        int rng10 = (int)std::lround(d.range[lvl] * 10.0f);
        int rate10 = (int)std::lround(10.0f / d.cd[lvl]);
        switch (type) {
            case kTFrost:
                snprintf(buf, n, "DMG %d  RNG %d.%d  SLOW %d%%", (int)d.dmg[lvl], rng10 / 10, rng10 % 10, (int)std::lround(d.fx[lvl] * 100.0f));
                break;
            case kTFlame:
                snprintf(buf, n, "FIRE %d/S  RNG %d.%d  HIT %d", (int)d.fx[lvl], rng10 / 10, rng10 % 10, (int)d.dmg[lvl]);
                break;
            case kTTesla:
                snprintf(buf, n, "DMG %d  RNG %d.%d  JUMPS %d", (int)d.dmg[lvl], rng10 / 10, rng10 % 10, (int)d.fx[lvl]);
                break;
            default:
                snprintf(buf, n, "DMG %d  RNG %d.%d  RATE %d.%d/S", (int)d.dmg[lvl], rng10 / 10, rng10 % 10, rate10 / 10, rate10 % 10);
        }
    }

    void DrawPanel(bmo::Canvas& c) {
        using namespace bmo;
        Rect r = PanelRect();
        DrawBox(c, r, Col(0x0E151C), Col(deny_t_ > 0 ? 0xE04040 : 0x7FA6CC));
        char buf[48];
        int x = r.x0 + 8, y = r.y0 + 5;
        if (menu_ == kMenuBuild) {
            PixText(c, x, y, "BUILD", 1, Col(0x7FA6CC));
            int n = UnlockedCount();
            for (int i = 0; i < n; i++) {
                const TowerDef& d = Def(i);
                int ry = r.y0 + 17 + i * kBuildRowH;
                bool sel = i == menu_sel_;
                if (sel) c.Fill(r.x0 + 3, ry - 5, r.x1 - r.x0 - 6, kBuildRowH - 1, Col(0x24405E));
                DrawTowerArt(c, (float)(x + 17), (float)(ry + 3), i, 0, 0, 0.75f);
                PixText(c, x + 28, ry, d.name, 1, Col(sel ? 0xFFFFFF : 0xB8C7D6));
                snprintf(buf, sizeof(buf), "%d", d.cost);
                PixText(c, r.x1 - 10 - PixTextW(buf, 1), ry, buf, 1, Col(gold_ >= d.cost ? 0xFFD23C : 0xE05050));
                if (sel) PixText(c, x, ry, ">", 1, Col(0xFFFFFF));
            }
            StatLine(buf, sizeof(buf), menu_sel_, 0);
            PixText(c, x, r.y0 + 17 + n * kBuildRowH + 9, Def(menu_sel_).info, 1, Col(0x7FA6CC));
            PixText(c, x, r.y0 + 17 + n * kBuildRowH - 2, buf, 1, Col(0x8FA3B8));
        } else {
            int ti = TowerAt(cur_x_, cur_y_);
            if (ti < 0) return;
            const Tower& t = tw_[ti];
            const TowerDef& d = Def(t.type);
            snprintf(buf, sizeof(buf), "%s  LV %d", d.name, t.lvl + 1);
            PixText(c, x, y, buf, 1, Col(0x7FA6CC));
            // строки: улучшить / продать
            for (int i = 0; i < 2; i++) {
                int ry = r.y0 + 16 + i * 12;
                bool sel = i == menu_sel_;
                if (sel) c.Fill(r.x0 + 3, ry - 2, r.x1 - r.x0 - 6, 11, Col(0x24405E));
                if (sel) PixText(c, x, ry, ">", 1, Col(0xFFFFFF));
                if (i == 0) {
                    PixText(c, x + 10, ry, "UPGRADE", 1, Col(sel ? 0xFFFFFF : 0xB8C7D6));
                    if (t.lvl >= 2) {
                        snprintf(buf, sizeof(buf), "MAX");
                        PixText(c, r.x1 - 10 - PixTextW(buf, 1), ry, buf, 1, Col(0x8FA3B8));
                    } else {
                        snprintf(buf, sizeof(buf), "%d", d.upg[t.lvl]);
                        PixText(c, r.x1 - 10 - PixTextW(buf, 1), ry, buf, 1, Col(gold_ >= d.upg[t.lvl] ? 0xFFD23C : 0xE05050));
                    }
                } else {
                    PixText(c, x + 10, ry, sell_confirm_ ? "SURE? PRESS OK" : "SELL", 1, Col(sell_confirm_ ? 0xFF8080 : (sel ? 0xFFFFFF : 0xB8C7D6)));
                    snprintf(buf, sizeof(buf), "+%d", SellValue(ti));
                    PixText(c, r.x1 - 10 - PixTextW(buf, 1), ry, buf, 1, Col(0x7CFFB2));
                }
            }
            StatLine(buf, sizeof(buf), t.type, t.lvl);
            PixText(c, x, r.y0 + 16 + 24 + 3, buf, 1, Col(0x8FA3B8));
            if (t.lvl < 2) {
                char b2[48];
                StatLine(b2, sizeof(b2), t.type, t.lvl + 1);
                PixText(c, x, r.y0 + 16 + 24 + 13, b2, 1, Col(0x7CFFB2));
            } else {
                PixText(c, x, r.y0 + 16 + 24 + 13, d.perk, 1, Col(0xFFD23C));
            }
        }
    }

    // --------- HUD ---------
    void BuildHudText() {
        snprintf(top_l_, sizeof(top_l_), "%d", gold_);
        snprintf(top_m_, sizeof(top_m_), "LV %d  WAVE %d/%d", level_, std::max(1, wave_), BMO_TD_WAVES);
        if (state_ == kPlay && phase_ == kPrep) {
            snprintf(bot_, sizeof(bot_), "WAVE %d IN %d   BACK = SEND NOW", wave_ + 1, (int)std::ceil(std::max(0.0f, prep_t_)));
        } else if (state_ == kPlay) {
            snprintf(bot_, sizeof(bot_), "%s   ENEMIES LEFT %d", phase_ == kFinal ? "LAST WAVE" : "WAVE INCOMING", enemies_alive() + (sq_n_ - sq_i_));
        } else {
            bot_[0] = 0;
        }
    }
    uint32_t TopKey() const {
        char b[96];
        snprintf(b, sizeof(b), "%s|%s|%d", top_l_, top_m_, chances_);
        return Fnv(b);
    }

    // Золотая монета: тёмный ободок, золотой диск, внутренний ободок, блик слева сверху и «ребро» посередине
    static void DrawCoin(bmo::Canvas& c, int cx, int cy) {
        Disc(c, cx, cy, 6, Col(0x7A4E00));
        Disc(c, cx, cy, 5, Col(0xFFC933));
        Disc(c, cx, cy, 3, Col(0xE0A010));
        Disc(c, cx, cy, 2, Col(0xFFD84D));
        c.Fill(cx - 1, cy - 2, 2, 5, Col(0xB07A00));  // рельеф в центре
        c.Fill(cx - 4, cy - 3, 2, 1, Col(0xFFF3B0));   // блик
        c.Fill(cx - 3, cy - 4, 2, 1, Col(0xFFF3B0));
    }

    void DrawTop(bmo::Canvas& c) {
        using namespace bmo;
        c.Fill(0, 0, 320, kGridY, Col(0x0B1218));
        c.Fill(0, kGridY - 1, 320, 1, Col(0x2A3A4C));
        DrawCoin(c, 8, 8);
        PixText(c, 17, 4, top_l_, 1, Col(0xFFE27A));
        PixText(c, (320 - PixTextW(top_m_, 1)) / 2, 4, top_m_, 1, Col(0xB8C7D6));
        // шансы: «CH» и квадратики
        PixText(c, 252, 4, "CH", 1, Col(0x8FA3B8));
        for (int i = 0; i < BMO_TD_MAX_CHANCES; i++) {
            uint16_t cc = i < chances_ ? Col(0x7CFFB2) : Col(0x23323F);
            c.Fill(270 + i * 9, 3, 7, 9, Col(0x0B1218));
            c.Fill(271 + i * 9, 4, 5, 7, cc);
        }
    }

    void DrawBottom(bmo::Canvas& c) {
        using namespace bmo;
        c.Fill(0, kBottomY, 320, 16, Col(0x0B1218));
        c.Fill(0, kBottomY, 320, 1, Col(0x2A3A4C));
        if (bot_[0]) PixText(c, 6, kBottomY + 5, bot_, 1, Col(0xB8C7D6));
        if (state_ == kPlay) {
            // подсказка справа: что делает OK под курсором
            const char* hint = menu_ != kMenuNone ? "" : (TowerAt(cur_x_, cur_y_) >= 0 ? "OK: TOWER" : (CanBuildAt(cur_x_, cur_y_) ? "OK: BUILD" : ""));
            if (hint[0]) PixText(c, 314 - PixTextW(hint, 1), kBottomY + 5, hint, 1, Col(0x7FA6CC));
        }
    }

    // --------- надписи по центру ---------
    void AddBan(uint16_t col, const char* text) {
        if (ban_n_ < 3) {
            snprintf(ban_[ban_n_], sizeof(ban_[0]), "%s", text);
            ban_col_[ban_n_] = col;
            ban_n_++;
        }
    }

    void BuildBanner() {
        using namespace bmo;
        ban_n_ = 0;
        char b[40];
        if (state_ == kPlay && banner_t_ > 0 && menu_ == kMenuNone) {
            snprintf(b, sizeof(b), "LEVEL %d", level_);
            AddBan(Col(0x4FE8E0), b);
            if (new_tower_ >= 0) {
                snprintf(b, sizeof(b), "NEW TOWER: %s", Def(new_tower_).name);
                AddBan(Col(0xFFD23C), b);
            } else if (level_ % BMO_TD_CHECKPOINT_EVERY == 0) {
                AddBan(Col(0xFF6060), "BOSS LEVEL!");
            } else {
                AddBan(Col(0xB8C7D6), "BUILD TOWERS, THEN BACK = GO");
            }
        } else if (state_ == kWon) {
            snprintf(b, sizeof(b), "LEVEL %d CLEAR!", level_ - 1);
            AddBan(Col(0x7CFFB2), b);
            if (bonus_chance_) AddBan(Col(0xFFD23C), "BONUS: +1 CHANCE");
            if (banner_t_ > 0.8f) AddBan(Col(0xFFFFFF), "OK: NEXT LEVEL");
        } else if (state_ == kLost) {
            AddBan(Col(0xFF5050), "LEVEL FAILED");
            if (rollback_) {
                snprintf(b, sizeof(b), "NO CHANCES: BACK TO LEVEL %d", level_);
            } else {
                snprintf(b, sizeof(b), "CHANCE USED: %d LEFT", chances_);
            }
            AddBan(Col(0xFFD23C), b);
            if (banner_t_ > 0.8f) AddBan(Col(0xFFFFFF), "OK: CONTINUE");
        }
        ban_rect_ = Rect{0, 0, 0, 0};
        ban_key_ = 0;
        if (ban_n_ == 0) return;
        int w = 0;
        for (int i = 0; i < ban_n_; i++) w = std::max(w, bmo::PixTextW(ban_[i], i == 0 ? 2 : 1));
        w += 24;
        int h = 14 + 16 + (ban_n_ - 1) * 12;
        int x0 = (320 - w) / 2, y0 = 92 - h / 2 + 20;
        ban_rect_ = Rect{x0, y0, x0 + w, y0 + h};
        uint32_t k = 2166136261u;
        for (int i = 0; i < ban_n_; i++) k = Fnv(ban_[i], k);
        ban_key_ = k;
    }

    void DrawBanner(bmo::Canvas& c) {
        using namespace bmo;
        if (ban_n_ == 0) return;
        DrawBox(c, ban_rect_, Col(0x0E151C), Col(0x7FA6CC));
        int y = ban_rect_.y0 + 8;
        for (int i = 0; i < ban_n_; i++) {
            int sc = i == 0 ? 2 : 1;
            PixText(c, (320 - PixTextW(ban_[i], sc)) / 2, y, ban_[i], sc, ban_col_[i]);
            y += i == 0 ? 20 : 12;
        }
    }

    // --------- заставка ---------
    void DrawTitle(bmo::Canvas& c) {
        using namespace bmo;
        c.FillAll(Col(0x0B1218));
        // декоративная дорожка снизу
        for (int i = 0; i < 20; i++) {
            c.Fill(i * 16, 210, 16, 16, Col(0x56677A));
            c.Fill(i * 16 + 1, 211, 14, 14, Col(0x6F8399));
        }
        Disc(c, 40, 195, 5, Col(0xE0525C));
        Disc(c, 70, 195, 4, Col(0xF2D14B));
        DrawTowerArt(c, 160.0f, 198.0f, 0, 2, 15, 1.0f);
        DrawTowerArt(c, 200.0f, 198.0f, 1, 2, 0, 1.0f);
        DrawTowerArt(c, 240.0f, 198.0f, 0, 0, 14, 1.0f);
        DrawTowerArt(c, 270.0f, 198.0f, 1, 0, 0, 1.0f);
        const char* t1 = "TOWER";
        const char* t2 = "DEFENSE";
        PixText(c, (320 - PixTextW(t1, 4)) / 2, 22, t1, 4, Col(0x5AA9E6));
        PixText(c, (320 - PixTextW(t2, 4)) / 2, 54, t2, 4, Col(0xE6A15A));
        int y = 108;
        char buf[40];
        if (has_save_) {
            snprintf(buf, sizeof(buf), "CONTINUE  LEVEL %d", std::max(1, level_));
            PixText(c, 76, y, title_sel_ == 0 ? ">" : " ", 2, Col(0xFFFFFF));
            PixText(c, 96, y, buf, 2, Col(title_sel_ == 0 ? 0xFFFFFF : 0x8FA3B8));
            y += 24;
        }
        bool sel_new = !has_save_ || title_sel_ == 1;
        PixText(c, 76, y, sel_new ? ">" : " ", 2, Col(0xFFFFFF));
        PixText(c, 96, y, new_confirm_ ? "SURE? PRESS OK" : "NEW GAME", 2, Col(new_confirm_ ? 0xFF8080 : (sel_new ? 0xFFFFFF : 0x8FA3B8)));
        PixText(c, (320 - PixTextW("ARROWS: MOVE   OK: BUILD / UPGRADE", 1)) / 2, 160, "ARROWS: MOVE   OK: BUILD / UPGRADE", 1, Col(0x8FA3B8));
        PixText(c, (320 - PixTextW("BACK: SEND WAVE   GREEN: EXIT", 1)) / 2, 172, "BACK: SEND WAVE   GREEN: EXIT", 1, Col(0x8FA3B8));
    }

    // --------- сборка кадра ---------
    void BuildAndRender() {
        using namespace bmo;
        tr_.Begin();
        if (state_ == kTitle) {
            uint32_t key = (uint32_t)(title_sel_ + 1) * 4u + (new_confirm_ ? 1u : 0u) + (has_save_ ? 8u : 0u);
            tr_.Set(kSlotTitleMenu, MakeRect(60, 100, 200, 56), key);
        } else {
            BuildHudText();
            tr_.Set(kSlotTop, MakeRect(0, 0, 320, kGridY), TopKey());
            tr_.Set(kSlotBottom, MakeRect(0, kBottomY, 320, 16),
                    Fnv(bot_) + (uint32_t)(menu_ != kMenuNone) * 3u + (uint32_t)(cur_x_ * 131 + cur_y_ * 17) +
                        (uint32_t)((TowerAt(cur_x_, cur_y_) >= 0) * 7) + (uint32_t)(CanBuildAt(cur_x_, cur_y_) * 11));
            for (int i = 0; i < kMaxTw; i++) {
                const Tower& t = tw_[i];
                if (t.used) {
                    tr_.Set(kSlotTw + i, MakeRect(t.cx * kCell - 2, kGridY + t.cy * kCell - 2, kCell + 4, kCell + 4),
                            (uint32_t)(t.type | (t.lvl << 4) | (t.angle << 8)) + 1u);
                }
            }
            for (int i = 0; i < kMaxEn; i++) {
                if (en_[i].alive && en_[i].pos > -0.9f) {
                    tr_.Set(kSlotEn + i, EnemyRect(en_[i], ex_[i], ey_[i]),
                            (uint32_t)(en_[i].type | ((en_[i].flash > 0 ? 1 : 0) << 4) |
                                       ((int)(8.0f * en_[i].hp / en_[i].maxhp) << 5) | ((en_[i].slow_t > 0 ? 1 : 0) << 9) |
                                       ((en_[i].burn_t > 0 ? 1 : 0) << 10)) +
                                1u);
                }
            }
            for (int i = 0; i < kMaxProj; i++) {
                if (pr_[i].used) {
                    tr_.Set(kSlotProj + i, MakeRect((int)pr_[i].x - 3, (int)pr_[i].y - 3, 7, 7), (uint32_t)pr_[i].kind + 1u);
                }
            }
            for (int i = 0; i < kMaxBolt; i++) {
                if (bolts_[i].used) {
                    int bx0 = std::min(bolts_[i].x0, bolts_[i].x1) - 4, by0 = std::min(bolts_[i].y0, bolts_[i].y1) - 4;
                    int bx1 = std::max(bolts_[i].x0, bolts_[i].x1) + 5, by1 = std::max(bolts_[i].y0, bolts_[i].y1) + 5;
                    tr_.Set(kSlotBolt + i, MakeRect(bx0, by0, bx1 - bx0, by1 - by0),
                            (uint32_t)(bolts_[i].t * 100.0f) + (uint32_t)(bolts_[i].x1 * 7 + bolts_[i].y1 * 13) + 1u);
                }
            }
            for (int i = 0; i < kMaxFx; i++) {
                if (fx_[i].used) {
                    int r = fx_[i].r + 1;
                    tr_.Set(kSlotFx + i, MakeRect(fx_[i].x - r, fx_[i].y - r, 2 * r + 1, 2 * r + 1),
                            (uint32_t)(fx_[i].t * 60.0f) + 1u);
                }
            }
            if (state_ == kPlay) {
                bool blink = ((int)(anim_t_ * 3.0f) & 1) != 0;
                tr_.Set(kSlotCursor, MakeRect(cur_x_ * kCell, kGridY + cur_y_ * kCell, kCell, kCell),
                        (uint32_t)((blink ? 1 : 2) + (CanBuildAt(cur_x_, cur_y_) ? 4 : 0)));
                float rx, ry;
                int rpx;
                if (RangeInfo(&rx, &ry, &rpx)) {
                    tr_.Set(kSlotRange, MakeRect((int)rx - rpx - 1, (int)ry - rpx - 1, 2 * rpx + 3, 2 * rpx + 3),
                            (uint32_t)(rpx * 1000 + cur_x_ * 20 + cur_y_ + 1));
                }
                if (menu_ != kMenuNone) {
                    int ti = TowerAt(cur_x_, cur_y_);
                    uint32_t aff = 0;  // какие постройки сейчас по карману: от этого зависит цвет цен
                    for (int tt = 0; tt < kTowerTypes; tt++) {
                        if (Def(tt).unlock <= level_ && gold_ >= Def(tt).cost) aff |= 1u << tt;
                    }
                    uint32_t key = (uint32_t)(menu_ * 100 + menu_sel_ * 10) + (sell_confirm_ ? 1u : 0u) +
                                   (deny_t_ > 0 ? 2u : 0u) + (uint32_t)(ti >= 0 ? tw_[ti].lvl * 1000 : 0);
                    key = key * 64u + aff;
                    key = key * 2u + (ti >= 0 && tw_[ti].lvl < 2 && gold_ >= Def(tw_[ti].type).upg[tw_[ti].lvl] ? 1u : 0u);
                    tr_.Set(kSlotPanel, PanelRect(), key + 1u);
                }
            }
            BuildBanner();
            if (ban_n_ > 0) {
                tr_.Set(kSlotBanner, ban_rect_, ban_key_ + 1u);
            }
        }
        int n = tr_.Collect(rects_, 256);
        n = MergeRects(rects_, n);
        rend_.Render(rects_, n, [this](Canvas& c) { DrawScene(c); });
        tr_.Commit();
    }

    void DrawScene(bmo::Canvas& c) {
        using namespace bmo;
        if (state_ == kTitle) {
            DrawTitle(c);
            return;
        }
        DrawTerrain(c);
        if (state_ == kPlay) DrawRange(c);
        for (const auto& t : tw_) {
            if (t.used && c.Touches(MakeRect(t.cx * kCell - 2, kGridY + t.cy * kCell - 2, kCell + 4, kCell + 4))) DrawTower(c, t);
        }
        for (int i = 0; i < kMaxEn; i++) {
            if (en_[i].alive && en_[i].pos > -0.9f && c.Touches(EnemyRect(en_[i], ex_[i], ey_[i]))) DrawEnemy(c, i);
        }
        for (const auto& p : pr_) {
            if (!p.used) continue;
            if (p.kind == kTGun) {
                c.Fill((int)p.x - 1, (int)p.y - 1, 3, 3, Col(0xFFF2A0));
            } else if (p.kind == kTFrost) {
                Disc(c, (int)p.x, (int)p.y, 3, Col(0x2A6A94));
                Disc(c, (int)p.x, (int)p.y, 2, Col(0x9AE0FF));
                c.Pixel((int)p.x, (int)p.y, Col(0xFFFFFF));
            } else if (p.kind == kTSniper) {
                c.Fill((int)p.x - 2, (int)p.y - 2, 5, 5, Col(0x1F3A12));
                c.Fill((int)p.x - 1, (int)p.y - 1, 3, 3, Col(0xDFFF9A));
            } else if (p.kind == kTFlame) {
                Disc(c, (int)p.x, (int)p.y, 3, Col(0xB03A1A));
                Disc(c, (int)p.x, (int)p.y, 2, Col(0xFF8A2A));
                c.Pixel((int)p.x, (int)p.y, Col(0xFFE066));
            } else {
                Disc(c, (int)p.x, (int)p.y, 3, Col(0x2B1A10));
                Disc(c, (int)p.x, (int)p.y, 2, Col(0xFFB347));
            }
        }
        for (const auto& b : bolts_) {
            if (b.used) DrawBolt(c, b);
        }
        for (const auto& f : fx_) {
            if (f.used) DrawFx(c, f);
        }
        if (state_ == kPlay) {
            bool blink = ((int)(anim_t_ * 3.0f) & 1) != 0;
            uint16_t cc = CanBuildAt(cur_x_, cur_y_) ? Col(blink ? 0xFFFFFF : 0xB0C4D8) : Col(blink ? 0xFFD23C : 0xB09030);
            int x = cur_x_ * kCell, y = kGridY + cur_y_ * kCell;
            c.Fill(x, y, kCell, 1, cc);
            c.Fill(x, y + kCell - 1, kCell, 1, cc);
            c.Fill(x, y, 1, kCell, cc);
            c.Fill(x + kCell - 1, y, 1, kCell, cc);
        }
        DrawTop(c);
        DrawBottom(c);
        if (state_ == kPlay && menu_ != kMenuNone) DrawPanel(c);
        DrawBanner(c);
    }
};

inline int BmoTd::Unlocked(int level) {
    int k = 0;
    for (int t = 0; t < kTowerTypes; t++) k += Def(t).unlock <= level ? 1 : 0;
    return k;
}
