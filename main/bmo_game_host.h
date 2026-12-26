// BMO: интерфейс «игра <-> железо». Игры (bmo_dino.h, bmo_galaga.h) не знают про ESP-IDF:
// всё, что нужно от платы, они берут отсюда. Поэтому их можно запускать и проверять на Mac.

#pragma once

#include <cstdint>

// Биты кнопок совпадают с enum BmoButton в bmo_buttons.h (бит = 1 << номер кнопки)
enum : uint8_t {
    kKeyUp = 1 << 0,
    kKeyDown = 1 << 1,
    kKeyLeft = 1 << 2,
    kKeyRight = 1 << 3,
    kKeyOk = 1 << 4,    // треугольник
    kKeyBack = 1 << 5,  // красная
    kKeyMenu = 1 << 6,  // зелёная (выход из игры)
};

// Звуки игр (проигрываются в отдельной задаче, игру не задерживают)
enum BmoSfx : int {
    kSfxJump = 0,
    kSfxDie,
    kSfxMilestone,
    kSfxShoot,
    kSfxEnemyHit,
    kSfxPlayerHit,
    kSfxLevelUp,
    kSfxStart,
};

class BmoGameHost {
public:
    virtual ~BmoGameHost() = default;
    virtual uint8_t Held() = 0;          // кнопки, нажатые прямо сейчас (биты kKey*)
    virtual uint8_t TakePressed() = 0;   // кнопки, нажатые с прошлого вызова (не пропускает короткие нажатия)
    virtual int64_t NowUs() = 0;         // время, микросекунды
    virtual uint32_t Rand() = 0;         // случайное число
    // Выгрузка прямоугольника кадра на панель: x0,y0 включительно, x1,y1 не включительно
    virtual void Present(const uint16_t* pixels, int x0, int y0, int x1, int y1) = 0;
    virtual void Sfx(int id) = 0;
    virtual int GetHi(int game) = 0;     // рекорд: 0 — динозаврик, 1 — мухи; 2 — сохранение «Защиты базы»
    virtual void SetHi(int game, int value) = 0;
    virtual void FrameEnd() = 0;         // конец кадра: отдать процессор другим задачам
    virtual void Alive() = 0;            // «игрок не спит» (не гасить экран)
};
