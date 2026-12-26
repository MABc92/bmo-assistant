// BMO: настройки игр. Все числа — в одном месте, с комментариями.
// Меняешь число -> пересобираешь прошивку (bmo_build.ps1) -> играешь.
// Скорости даны в пикселях в секунду (экран 320x240), время — в секундах/миллисекундах.

#pragma once

// ---------------- Общее ----------------
// Порядок байт цвета при прямой отправке на панель. 1 — как в LVGL (swap_bytes). Если цвета
// на экране «не те» (красный вместо синего, странные оттенки) — поставь 0 и пересобери.
#ifndef BMO_GFX_SWAP_BYTES
#define BMO_GFX_SWAP_BYTES 1
#endif

// ---------------- Динозаврик (как Chrome T-Rex) ----------------
#define BMO_DINO_START_SPEED   230.0f  // скорость бега в начале, пикс/с (Chrome при 60 к/с: 360)
#define BMO_DINO_MAX_SPEED     470.0f  // потолок скорости (Chrome: 780)
#define BMO_DINO_ACCEL           3.5f  // прибавка скорости, пикс/с за каждую секунду игры
#define BMO_DINO_GRAVITY      1800.0f  // «тяжесть» прыжка, пикс/с²; больше — короче прыжок
#define BMO_DINO_JUMP_SPEED    640.0f  // стартовая скорость прыжка, пикс/с (высота ~114 пикселей)
#define BMO_DINO_DROP_FACTOR      3.0f // во сколько раз быстрее падаем, если зажать «вниз» в воздухе
#define BMO_DINO_X                28   // где стоит динозавр по горизонтали
#define BMO_DINO_HORIZON_Y       196   // высота линии земли на экране (пикс сверху)
#define BMO_DINO_GAP_COEF         0.6f // множитель промежутка между препятствиями (больше — реже)
#define BMO_DINO_GAP_TIME         0.30f // добавка к промежутку: столько секунд бега (больше — легче между прыжками)
#define BMO_DINO_LARGE_TRIPLE_SPEED 340.0f // с какой скорости большие кактусы бывают «втроём»
#define BMO_DINO_PTERO_MIN_SPEED 320.0f // с какой скорости появляются птеродактили
#define BMO_DINO_PTERO_CHANCE      25   // шанс птеродактиля вместо кактуса, % (после мин. скорости)
#define BMO_DINO_RESTART_DELAY_MS 700   // сколько ждать после проигрыша, прежде чем принять кнопку

// ---------------- Стрельба по мухам (Galaga-подобная, экран горизонтально 320x240) ----------------
#define BMO_GAL_SHIP_SPEED      140.0f  // скорость корабля влево/вправо, пикс/с
#define BMO_GAL_BULLET_SPEED    380.0f  // скорость выстрела игрока, пикс/с
#define BMO_GAL_FIRE_COOLDOWN     0.16f // пауза между выстрелами, с (при удержании кнопки стреляет сама)
#define BMO_GAL_MAX_BULLETS         3   // сколько выстрелов игрока может быть на экране одновременно
#define BMO_GAL_LIVES               2   // запасных кораблей (всего 3 жизни: текущий + 2). Больше не бывает
#define BMO_GAL_ENTER_TIME        1.5f  // сколько секунд муха летит на своё место в строю
#define BMO_GAL_ENTER_STAGGER     0.07f // задержка между вылетами мух в начале волны, с
#define BMO_GAL_SWAY_AMP         32.0f  // размах покачивания строя, пикс
#define BMO_GAL_SWAY_SPEED        0.9f  // скорость покачивания строя, рад/с (растёт с волной)
#define BMO_GAL_DIVE_SPEED       80.0f  // скорость пикирования мухи вниз на 1-й волне, пикс/с
#define BMO_GAL_DIVE_SPEED_STEP   7.0f  // на сколько быстрее с каждой следующей волной
#define BMO_GAL_DIVE_SPEED_MAX  140.0f  // потолок скорости пикирования
#define BMO_GAL_ATTACK_EVERY      2.6f  // раз в сколько секунд муха идёт в атаку на 1-й волне
#define BMO_GAL_ATTACK_STEP       0.2f  // на сколько чаще с каждой волной
#define BMO_GAL_ATTACK_MIN        1.0f  // чаще атаковать не будут
#define BMO_GAL_ENEMY_BULLET     110.0f // скорость выстрела мухи, пикс/с (стреляют со 2-й волны)
#define BMO_GAL_DROP_CHANCE        50   // шанс аптечки (+1 жизнь) из последней мухи волны, %
#define BMO_GAL_UPGRADE_CHANCE     50   // шанс улучшения оружия (урон x2 ИЛИ двойной выстрел через раз), %
#define BMO_GAL_ITEM_SPEED       55.0f  // скорость падения аптечки/улучшения, пикс/с
#define BMO_GAL_PACK_BONUS        500   // очки, если подобрали то, что уже есть (жизни полные / улучшение уже стоит)
#define BMO_GAL_UPGRADE_LOST_ON_DEATH 1 // 1 — улучшения пропадают, когда корабль уничтожен; 0 — до конца игры
#define BMO_GAL_RESTART_DELAY_MS 1000   // после проигрыша кнопка принимается не сразу

// ---- Волны и боссы (Стрельба по мухам) ----
#define BMO_GAL_DIVE_STEP_LEVELS    5   // сколько уровней подряд пикирует одинаковое число мух (1, потом 2, потом 3 ...)
#define BMO_GAL_BOSS_EVERY          5   // каждый N-й уровень — босс-раунд
#define BMO_GAL_BOSS_HP_BASE       25   // «здоровье» большого босса на первом боссе (попаданий по 1 урону)
#define BMO_GAL_BOSS_HP_STEP       15   // на сколько больше с каждым следующим боссом
#define BMO_GAL_BOSS_MINI_EVERY   2.2f  // раз в сколько секунд босс выпускает маленькую муху (чуть чаще с уровнем)
#define BMO_GAL_BOSS_POINTS       1000  // очки за босса, умножаются на номер босса

// ---------------- Защита базы (Tower Defense) ----------------
#define BMO_TD_WAVES                5      // волн в одном уровне
#define BMO_TD_START_GOLD          35      // золото в начале 1-го уровня: хватает ровно на одну башню (пулемёт 30)
#define BMO_TD_START_GOLD_PER_LEVEL 10     // на сколько больше стартового золота с каждым следующим уровнем
#define BMO_TD_START_GOLD_MAX     200      // потолок стартового золота. Золото в каждом уровне начинается заново
#define BMO_TD_START_CHANCES        2      // шансов в кампании (проигрыш уровня тратит один и начинает уровень заново на той же карте)
#define BMO_TD_MAX_CHANCES          5      // больше шансов накопить нельзя
#define BMO_TD_CHECKPOINT_EVERY     5      // чекпоинты: уровни 5, 10, 15 ... (шансов нет — откат к последнему чекпоинту)
#define BMO_TD_BONUS_PERCENT       25      // шанс бонуса «+1 шанс» после пройденного уровня, %
#define BMO_TD_PREP_FIRST_S      15.0f     // пауза перед 1-й волной уровня, с (можно прервать красной кнопкой)
#define BMO_TD_PREP_BREAK_S       8.0f     // пауза между волнами, с
#ifndef BMO_TD_HP_PER_LEVEL
#define BMO_TD_HP_PER_LEVEL      0.22f     // на сколько крепче враги с каждым уровнем (доля от базового здоровья)
#endif
#ifndef BMO_TD_HP_PER_WAVE
#define BMO_TD_HP_PER_WAVE      0.20f     // и с каждой волной внутри уровня
#endif
#define BMO_TD_SELL_PERCENT        70      // сколько золота возвращается при продаже башни, %
#define BMO_TD_PATH_MIN            56      // длина дорожки (клеток): от и до — сложность одна и та же
#define BMO_TD_PATH_MAX            72
#define BMO_TD_TURNS_MIN            8      // число поворотов дорожки: от и до
#define BMO_TD_TURNS_MAX           18
// Размер волны: BASE + PER_WAVE*номер_волны + номер_волны^2/SQ_DIV + (уровень-1)/2
#define BMO_TD_WAVE_BASE            3
#define BMO_TD_WAVE_PER_WAVE        2
#define BMO_TD_WAVE_SQ_DIV          2      // меньше число — быстрее растут последние волны
#define BMO_TD_WAVE_BONUS_BASE      8      // золото за выпущенную волну: BASE + PER_WAVE*номер_волны
#define BMO_TD_WAVE_BONUS_PER_WAVE  4
// Крепость и награда врагов (множители ко всем типам к таблице в bmo_td.h). Подобрано стендом sim_td_bal:
// ленивый игрок (1 башня, без улучшений) проигрывает на 3-й волне, уверенный игрок проходит ранние уровни
#ifndef BMO_TD_HP_SCALE
#define BMO_TD_HP_SCALE            1.6f
#endif
#ifndef BMO_TD_REWARD_SCALE
#define BMO_TD_REWARD_SCALE        1.2f
#endif
