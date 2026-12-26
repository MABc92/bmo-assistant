// BMO: генератор карт для «Защиты базы». Карта — сетка 20x13 клеток; враги идут по дорожке слева (вход)
// направо (база). Из одного числа-зерна (seed) всегда получается одна и та же карта — поэтому после
// проигрыша уровень начинается на той же карте.
//
// Сложность одна и та же на любой карте: длина дорожки и число поворотов берутся из узкого коридора
// (BMO_TD_PATH_MIN..MAX, BMO_TD_TURNS_MIN..MAX), дорожка никогда не касается сама себя (между витками
// всегда есть клетка для башен). Не зависит от ESP-IDF.

#pragma once

#include <cstdint>
#include <cstring>

#include "bmo_games_config.h"

class BmoTdMap {
public:
    static constexpr int kCols = 20;
    static constexpr int kRows = 13;
    static constexpr int kMaxPath = kCols * kRows;

    uint8_t cell[kRows][kCols];  // 0 — можно строить, 1 — дорожка
    int8_t px[kMaxPath];         // клетки дорожки по порядку: от входа к базе
    int8_t py[kMaxPath];
    int n = 0;                   // длина дорожки
    int turns = 0;               // число поворотов
    bool fallback = false;       // true — генератор не справился, взята запасная «змейка» (в проверках не должно быть)

    BmoTdMap() { memset(cell, 0, sizeof(cell)); }

    void Generate(uint32_t seed) {
        uint32_t s = seed * 2654435761u + 0x9E3779B9u;
        fallback = false;
        for (int attempt = 0; attempt < 24; attempt++) {
            s = s * 1664525u + 1013904223u;
            rng_ = (s ^ (s >> 15)) | 1u;
            if (TryWalk()) {
                return;
            }
        }
        Serpentine(seed);
        fallback = true;
    }

    static int CountTurns(const int8_t* x, const int8_t* y, int n) {
        int t = 0;
        for (int i = 1; i + 1 < n; i++) {
            if (x[i + 1] - x[i] != x[i] - x[i - 1] || y[i + 1] - y[i] != y[i] - y[i - 1]) {
                t++;
            }
        }
        return t;
    }

private:
    static constexpr int kMinLen = BMO_TD_PATH_MIN;
    static constexpr int kMaxLen = BMO_TD_PATH_MAX;
    static constexpr int kBudget = 6000;     // сколько шагов поиска даём одной попытке
    static constexpr int kMinSpread = 9;     // дорожка занимает не меньше стольких рядов по высоте (чтобы карта не жалась к краю)
    static constexpr int kRightBias = 35;    // % шагов, где «вправо» пробуется первым (меньше — извилистее)
    uint32_t rng_ = 1;

    uint32_t Next() {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return rng_;
    }

    void MakeOrder(uint8_t* o) {
        for (int i = 0; i < 4; i++) o[i] = (uint8_t)i;  // 0 вправо, 1 вверх, 2 вниз, 3 влево
        for (int i = 3; i > 0; i--) {
            int j = (int)(Next() % (uint32_t)(i + 1));
            uint8_t t = o[i];
            o[i] = o[j];
            o[j] = t;
        }
        if ((int)(Next() % 100) < kRightBias) {
            for (int i = 0; i < 4; i++) {
                if (o[i] == 0) {
                    uint8_t t = o[0];
                    o[0] = 0;
                    o[i] = t;
                    break;
                }
            }
        }
    }

    // Поиск пути по «решётке» с шагом 2 клетки (узлы — клетки с чётными координатами, между соседними
    // узлами — одна промежуточная клетка). Так дорожка физически не может коснуться сама себя: между
    // параллельными кусками всегда остаётся клетка под башни. Поиск в глубину с возвратом, без рекурсии.
    bool TryWalk() {
        constexpr int kLC = (kCols + 1) / 2;  // узлов по горизонтали (10)
        constexpr int kMaxNodes = 80;
        constexpr int kMinSteps = (kMinLen - 2 + 1) / 2;  // шагов между узлами (длина клеток = 2*шагов + 2)
        constexpr int kMaxSteps = (kMaxLen - 2) / 2;
        static const int8_t dx[4] = {1, 0, 0, -1}, dy[4] = {0, -1, 1, 0};
        const int lrows = (Next() & 1u) ? (kRows + 1) / 2 : (kRows - 1) / 2;  // 7 или 6 рядов узлов
        const int yoff = (lrows == (kRows + 1) / 2) ? 0 : 1;
        uint8_t used[(kRows + 1) / 2][kLC];
        memset(used, 0, sizeof(used));
        int lx[kMaxNodes], ly[kMaxNodes];
        uint8_t order[kMaxNodes][4];
        uint8_t tried[kMaxNodes];
        int m = 0;
        auto push = [&](int x, int y) {
            lx[m] = x;
            ly[m] = y;
            used[y][x] = 1;
            MakeOrder(order[m]);
            tried[m] = 0;
            m++;
        };
        push(0, (int)(Next() % (uint32_t)lrows));
        int nodes = 0;
        while (m > 0) {
            if (++nodes > kBudget) {
                return false;
            }
            int t = m - 1;
            if (tried[t] >= 4) {
                m--;
                used[ly[m]][lx[m]] = 0;
                continue;
            }
            int d = order[t][tried[t]++];
            int nx = lx[t] + dx[d], ny = ly[t] + dy[d];
            if (nx < 0 || ny < 0 || nx >= kLC || ny >= lrows || used[ny][nx]) {
                continue;
            }
            int steps = m;  // шагов будет столько после добавления узла
            if (steps > kMaxSteps || steps + (kLC - 1 - nx) > kMaxSteps) {
                continue;
            }
            push(nx, ny);
            if (nx == kLC - 1 && steps >= kMinSteps) {
                // собираем клетки: узлы и промежуточные между ними, в конце ещё одна клетка (последний столбец)
                n = 0;
                memset(cell, 0, sizeof(cell));
                auto add = [&](int x, int y) {
                    px[n] = (int8_t)x;
                    py[n] = (int8_t)y;
                    cell[y][x] = 1;
                    n++;
                };
                for (int i = 0; i < m; i++) {
                    if (i > 0) {
                        add(lx[i - 1] + lx[i], yoff + ly[i - 1] + ly[i]);  // середина между узлами
                    }
                    add(2 * lx[i], yoff + 2 * ly[i]);
                }
                add(kCols - 1, yoff + 2 * ly[m - 1]);
                turns = CountTurns(px, py, n);
                int ymin = kRows, ymax = 0;
                for (int i = 0; i < n; i++) {
                    ymin = py[i] < ymin ? py[i] : ymin;
                    ymax = py[i] > ymax ? py[i] : ymax;
                }
                if (n >= kMinLen && n <= kMaxLen && turns >= BMO_TD_TURNS_MIN && turns <= BMO_TD_TURNS_MAX &&
                    ymax - ymin + 1 >= kMinSpread) {
                    return true;
                }
            }
        }
        return false;
    }

    // Запасной вариант: три горизонтали «змейкой» (62 клетки), зеркально по высоте в зависимости от seed
    void Serpentine(uint32_t seed) {
        memset(cell, 0, sizeof(cell));
        n = 0;
        auto add = [&](int x, int y) {
            if (seed & 1u) y = kRows - 1 - y;
            px[n] = (int8_t)x;
            py[n] = (int8_t)y;
            cell[y][x] = 1;
            n++;
        };
        for (int x = 0; x <= 18; x++) add(x, 2);
        for (int y = 3; y <= 5; y++) add(18, y);
        for (int x = 18; x >= 1; x--) add(x, 6);
        for (int y = 7; y <= 9; y++) add(1, y);
        for (int x = 1; x <= 19; x++) add(x, 10);
        turns = CountTurns(px, py, n);
    }
};
