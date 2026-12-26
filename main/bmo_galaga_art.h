// Спрайты «Стрельбы по мухам». Нарисованы с нуля (генератор: mac_test/gen_galaga_art.py).
// Буквы: . прозрачно; M основной цвет; D тень; W крыло; E глаз; P зрачок; Y рожки.
// Корабль: T бирюзовый, U тёмный, W белый, R красный, L светлый, Y жёлтый.

#pragma once

namespace bmo_galaga_art {

constexpr int kFlyAW = 13;
constexpr int kFlyAH = 11;
constexpr const char* const kFlyA[11] = {
    "....MMMMM....",
    "...EEMMMEE...",
    "...EPMMMPE...",
    "W..MMMMMMM..W",
    "WWW.MMDMM.WWW",
    ".WWW.MMM.WWW.",
    "..WW.MDM.WW..",
    ".....MDM.....",
    ".....DMD.....",
    "....D...D....",
    "...D.....D...",
};

constexpr int kFlyBW = 13;
constexpr int kFlyBH = 11;
constexpr const char* const kFlyB[11] = {
    "....MMMMM....",
    "...EEMMMEE...",
    "...EPMMMPE...",
    "...MMMMMMM...",
    ".WW.MMDMM.WW.",
    "WWW..MMM..WWW",
    "WWW..MDM..WWW",
    ".WW..MDM..WW.",
    ".....DMD.....",
    "....D...D....",
    "...D.....D...",
};

constexpr int kBossAW = 17;
constexpr int kBossAH = 15;
constexpr const char* const kBossA[15] = {
    ".Y.............Y.",
    ".YY..MMMMMMM..YY.",
    ".WW.MMMMMMMMM.WW.",
    "WWWWMEEMMMEEMWWWW",
    ".WWWMEPMMMPEMWWW.",
    "..WWWMMMMMMMWWW..",
    "...WWDMMMMMDWW...",
    ".....DMMMMMD.....",
    ".....DMMDMMD.....",
    "......MMDMM......",
    "......MDDDM......",
    ".......MDM.......",
    ".....D..D..D.....",
    "...D.........D...",
    "..D...........D..",
};

constexpr int kBossBW = 17;
constexpr int kBossBH = 15;
constexpr const char* const kBossB[15] = {
    ".................",
    ".Y...MMMMMMM...Y.",
    ".YY.MMMMMMMMM.YY.",
    ".WW.MEEMMMEEM.WW.",
    "WWWWMEPMMMPEMWWWW",
    "WWWWWMMMMMMMWWWWW",
    ".WWW.DMMMMMD.WWW.",
    "..W..DMMMMMD..W..",
    ".....DMMDMMD.....",
    "......MMDMM......",
    "......MDDDM......",
    ".......MDM.......",
    ".....D..D..D.....",
    "...D.........D...",
    "..D...........D..",
};

constexpr int kShipW = 15;
constexpr int kShipH = 16;
constexpr const char* const kShip[16] = {
    ".......W.......",
    ".......W.......",
    "......TWT......",
    "......TWT......",
    "..R...TLT...R..",
    "..R..TTLTT..R..",
    "..T..TTLTT..T..",
    ".TT.UTTLTTU.TT.",
    ".TTUUTTTTTUUTT.",
    "TTTUUTTTTTUUTTT",
    "TTTUTTTTTTTUTTT",
    "TT.TTTUUUTTT.TT",
    "T..TT.....TT..T",
    "...Y.......Y...",
    "...Y.......Y...",
    "...............",
};

}  // namespace bmo_galaga_art
