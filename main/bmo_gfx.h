// BMO: быстрая графика для игр — перерисовывается только то, что изменилось.
//
// Как это работает (почему быстро):
//  - Игра каждый кадр сообщает «предметы» (динозавр, кактус, облако...): где они и в каком виде.
//  - Tracker сравнивает с прошлым кадром и находит прямоугольники, которые поменялись.
//  - Renderer рисует только эти прямоугольники в маленький буфер и отправляет на панель.
//  Полный экран 320x240 по SPI 40 МГц — минимум 31 мс; а изменившихся кусочков обычно
//  в 10-20 раз меньше, поэтому кадр занимает 2-5 мс и игра идёт ровно, 60 к/с.
//
// Файл не зависит от ESP-IDF (кроме выделения памяти через макросы) — его можно проверять на Mac.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "bmo_games_config.h"

#ifndef BMO_GFX_ALLOC_DMA  // память под буферы отправки (на плате — внутренняя DMA-память)
#define BMO_GFX_ALLOC_DMA(n) malloc(n)
#define BMO_GFX_FREE(p) free(p)
#endif

namespace bmo {

constexpr int kScreenW = 320;
constexpr int kScreenH = 240;

// RGB888 -> RGB565 в том порядке байт, который ждёт панель при прямой отправке
constexpr uint16_t Rgb(uint8_t r, uint8_t g, uint8_t b) {
    uint16_t v = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
#if BMO_GFX_SWAP_BYTES
    return (uint16_t)((v >> 8) | (v << 8));
#else
    return v;
#endif
}
constexpr uint16_t Hex(uint32_t c) { return Rgb((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c); }

// Прямоугольник: x0,y0 включительно, x1,y1 не включительно
struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool Empty() const { return x1 <= x0 || y1 <= y0; }
    int Area() const { return Empty() ? 0 : (x1 - x0) * (y1 - y0); }
    bool operator==(const Rect& o) const { return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1; }
};

inline Rect MakeRect(int x, int y, int w, int h) { return Rect{x, y, x + w, y + h}; }

inline Rect Clip(Rect r) {
    r.x0 = std::max(r.x0, 0);
    r.y0 = std::max(r.y0, 0);
    r.x1 = std::min(r.x1, kScreenW);
    r.y1 = std::min(r.y1, kScreenH);
    return r;
}

inline Rect Union(const Rect& a, const Rect& b) {
    return Rect{std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}

inline bool Overlap(const Rect& a, const Rect& b) {
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

// Картинка: 8 бит на пиксель, индекс в палитре игры; 0 — прозрачно
struct Img {
    const uint8_t* d = nullptr;
    int w = 0, h = 0;
};

// Холст: кусочек экрана (region), в который рисуют в экранных координатах.
// Всё, что за пределами кусочка, отбрасывается.
class Canvas {
public:
    Canvas(uint16_t* buf, const Rect& region) : buf_(buf), r_(region), stride_(region.x1 - region.x0) {}

    const Rect& region() const { return r_; }
    bool Touches(const Rect& o) const { return Overlap(o, r_); }

    void Fill(int x, int y, int w, int h, uint16_t c) {
        int x0 = std::max(x, r_.x0), x1 = std::min(x + w, r_.x1);
        int y0 = std::max(y, r_.y0), y1 = std::min(y + h, r_.y1);
        for (int yy = y0; yy < y1; yy++) {
            uint16_t* p = buf_ + (yy - r_.y0) * stride_ + (x0 - r_.x0);
            for (int xx = x0; xx < x1; xx++) {
                *p++ = c;
            }
        }
    }

    void FillAll(uint16_t c) { Fill(r_.x0, r_.y0, r_.x1 - r_.x0, r_.y1 - r_.y0, c); }

    void Pixel(int x, int y, uint16_t c) {
        if (x >= r_.x0 && x < r_.x1 && y >= r_.y0 && y < r_.y1) {
            buf_[(y - r_.y0) * stride_ + (x - r_.x0)] = c;
        }
    }

    // Кусок картинки (sx,sy,sw,sh) в точку (dx,dy); пиксели с индексом 0 пропускаются
    void Blit(const Img& im, int sx, int sy, int sw, int sh, int dx, int dy, const uint16_t* pal) {
        int cx0 = std::max(dx, r_.x0), cx1 = std::min(dx + sw, r_.x1);
        int cy0 = std::max(dy, r_.y0), cy1 = std::min(dy + sh, r_.y1);
        for (int yy = cy0; yy < cy1; yy++) {
            const uint8_t* s = im.d + (sy + (yy - dy)) * im.w + sx + (cx0 - dx);
            uint16_t* p = buf_ + (yy - r_.y0) * stride_ + (cx0 - r_.x0);
            for (int xx = cx0; xx < cx1; xx++, s++, p++) {
                uint8_t v = *s;
                if (v != 0) {
                    *p = pal[v];
                }
            }
        }
    }

    void Blit(const Img& im, int dx, int dy, const uint16_t* pal) { Blit(im, 0, 0, im.w, im.h, dx, dy, pal); }

private:
    uint16_t* buf_;
    Rect r_;
    int stride_;
};

// Следит за «предметами» и находит прямоугольники, которые надо перерисовать.
// Слот — постоянный номер предмета (динозавр = 0, кактус №1 = 5 ...). Игра каждый кадр:
// Begin(); Set(слот, где, ключ) для каждого видимого предмета; Collect(); ... Commit().
// «Ключ» — число, которое меняется, когда меняется картинка предмета (кадр анимации, счёт).
template <int N>
class Tracker {
public:
    Tracker() { memset(prev_, 0, sizeof(prev_)); memset(cur_, 0, sizeof(cur_)); }

    void Begin() {
        for (int i = 0; i < N; i++) {
            cur_[i].used = false;
        }
    }
    void Set(int slot, const Rect& r, uint32_t key) { cur_[slot] = Slot{Clip(r), key, true}; }

    // Всё надо перерисовать (первый кадр, возврат из паузы)
    void ForceFull() { force_ = true; }

    // Складывает изменившиеся прямоугольники в out (до max штук); возвращает их число
    int Collect(Rect* out, int max) {
        int n = 0;
        if (force_) {
            out[n++] = Rect{0, 0, kScreenW, kScreenH};
            force_ = false;
            return n;
        }
        for (int i = 0; i < N; i++) {
            const Slot& p = prev_[i];
            const Slot& c = cur_[i];
            if (p.used && c.used && p.r == c.r && p.key == c.key) {
                continue;
            }
            if (p.used && !p.r.Empty() && n < max) {
                out[n++] = p.r;
            }
            if (c.used && !c.r.Empty() && n < max) {
                out[n++] = c.r;
            }
        }
        return n;
    }

    void Commit() { memcpy(prev_, cur_, sizeof(prev_)); }

private:
    struct Slot {
        Rect r;
        uint32_t key;
        bool used;
    };
    Slot prev_[N];
    Slot cur_[N];
    bool force_ = true;
};

// Склеивает близкие прямоугольники (меньше отправок), возвращает новое число
inline int MergeRects(Rect* r, int n) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < n && !changed; i++) {
            for (int j = i + 1; j < n && !changed; j++) {
                Rect u = Union(r[i], r[j]);
                int ai = r[i].Area(), aj = r[j].Area();
                // Склеиваем, только если общий прямоугольник не намного больше суммы кусочков
                // (перекрывающиеся, но «крестом» лежащие кусочки отправляем по отдельности)
                if (u.Area() <= (ai + aj) * 5 / 4 + 64) {
                    r[i] = u;
                    r[j] = r[n - 1];
                    n--;
                    changed = true;
                }
            }
        }
    }
    return n;
}

// Рисует прямоугольники в небольшие буферы и отправляет на панель
class Renderer {
public:
    using PresentFn = std::function<void(const uint16_t*, int, int, int, int)>;

    ~Renderer() { Shutdown(); }

    // cap_px — размер одного буфера в пикселях (кусок шире/выше делится на полосы)
    bool Init(PresentFn present, int cap_px = 2048) {
        present_ = std::move(present);
        for (int attempt = 0; attempt < 3; attempt++) {
            bool ok = true;
            for (int i = 0; i < kBufs; i++) {
                buf_[i] = (uint16_t*)BMO_GFX_ALLOC_DMA((size_t)cap_px * 2);
                if (buf_[i] == nullptr) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                cap_ = cap_px;
                return true;
            }
            for (int i = 0; i < kBufs; i++) {
                if (buf_[i] != nullptr) {
                    BMO_GFX_FREE(buf_[i]);
                    buf_[i] = nullptr;
                }
            }
            cap_px /= 2;
        }
        return false;
    }

    void Shutdown() {
        for (int i = 0; i < kBufs; i++) {
            if (buf_[i] != nullptr) {
                BMO_GFX_FREE(buf_[i]);
                buf_[i] = nullptr;
            }
        }
    }

    // Рисует и отправляет прямоугольники. draw(Canvas&) — рисует сцену в данном холсте.
    template <class DrawFn>
    void Render(Rect* rects, int n, DrawFn&& draw) {
        for (int i = 0; i < n; i++) {
            Rect r = Clip(rects[i]);
            if (r.Empty()) {
                continue;
            }
            int w = r.x1 - r.x0;
            int rows = std::max(1, cap_ / w);
            for (int y = r.y0; y < r.y1; y += rows) {
                Rect band{r.x0, y, r.x1, std::min(y + rows, r.y1)};
                uint16_t* b = buf_[cur_];
                cur_ = (cur_ + 1) % kBufs;
                Canvas c(b, band);
                draw(c);
                present_(b, band.x0, band.y0, band.x1, band.y1);
                sent_px_ += band.Area();
                sent_rects_++;
            }
        }
    }

    // Статистика для проверки скорости (на Mac): сколько пикселей и кусочков отправлено
    long sent_px() const { return sent_px_; }
    long sent_rects() const { return sent_rects_; }
    void ResetStats() { sent_px_ = 0; sent_rects_ = 0; }

private:
    static constexpr int kBufs = 3;  // отправка идёт в фоне: пока уходит один буфер, рисуем в другой
    PresentFn present_;
    uint16_t* buf_[kBufs] = {nullptr, nullptr, nullptr};
    int cap_ = 0;
    int cur_ = 0;
    long sent_px_ = 0;
    long sent_rects_ = 0;
};

}  // namespace bmo
