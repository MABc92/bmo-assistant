#ifndef BMO_ANIM_CONFIG_H
#define BMO_ANIM_CONFIG_H

// ============================================================================
// ЕДИНЫЙ конфиг таймингов анимаций BMO (сценарий v2, 2026-11-13).
// Зеркало этой таблицы: BMO_PROJECT.md, раздел 18 «Сценарий анимаций v2».
//
// Как менять интервалы: правьте ТОЛЬКО этот файл (или переопределяйте константу
// в secrets.h ДО строки #include "bmo_anim_config.h" — переопределение победит).
// Названия констант = названия в сценарии, так что «сделай зевок через минуту»
// = поменять BMO_YAWN_FIRST_MIN.
// ============================================================================

// ---- Цепочка засыпания (минуты от последней активности) ----
#ifndef BMO_YAWN_FIRST_MIN
#define BMO_YAWN_FIRST_MIN   10.0  // первый зевок (yawn), яркость 100 -> 85%
#endif
#ifndef BMO_YAWN_SECOND_MIN
#define BMO_YAWN_SECOND_MIN  11.0  // два зевка подряд, яркость 85 -> 60%
#endif
#ifndef BMO_SLEEP_START_MIN
#define BMO_SLEEP_START_MIN  11.75 // сон (sleepy) 6 проходов, яркость 60 -> 25% плавно
#endif
#ifndef BMO_SCREEN_OFF_MIN
#define BMO_SCREEN_OFF_MIN   12.5  // экран гаснет (0%); микрофон слушает дальше
#endif

// ---- Жесты в простое (пул: smile_calm, pleased, smile_light, joy, pondering, awkward, laughing) ----
#ifndef BMO_GESTURE_MIN_S
#define BMO_GESTURE_MIN_S    20    // случайный жест каждые 20-40 с, один проход
#endif
#ifndef BMO_GESTURE_MAX_S
#define BMO_GESTURE_MAX_S    40
#endif

// ---- Разговор ----
#ifndef BMO_THINK_LONG_MS
#define BMO_THINK_LONG_MS    5000  // мозг молчит дольше — лицо pondering (задумался)
#endif
#ifndef BMO_BRAIN_TIMEOUT_MS
#define BMO_BRAIN_TIMEOUT_MS 30000 // мозг не ответил — ошибка (в сценарии 15 с, но модели
#endif                             // бывают медленнее 15 с; у каждой попытки свой срок, см. kBrainTries)

// ---- Ошибка ----
#ifndef BMO_ERROR_SAD_CHAIN
#define BMO_ERROR_SAD_CHAIN  1     // после 2 проходов error — один проход sad
#endif

// ---- Кнопки и меню (драйвер PCF8574: P0–P3 крестовина, P4 OK, P5 назад, P6 меню) ----
#ifndef BMO_BTN_LONG_MS
#define BMO_BTN_LONG_MS         800   // удержание дольше = долгое нажатие (зелёная: mute микрофона)
#endif
#ifndef BMO_BTN_REPEAT_DELAY_MS
#define BMO_BTN_REPEAT_DELAY_MS 400   // крестовина удерживается: автоповтор начинается через столько
#endif                                 //   после срабатывания долгого нажатия
#ifndef BMO_BTN_REPEAT_PERIOD_MS
#define BMO_BTN_REPEAT_PERIOD_MS 160  // и дальше идёт с таким периодом (громкость/яркость курсором)
#endif
#ifndef BMO_MENU_TIMEOUT_S
#define BMO_MENU_TIMEOUT_S      30    // простоя в меню столько секунд — меню закрывается само
#endif

// ---- Батарея (BAT -> АЦП IO9 через делитель 200к/200к, AdcBatteryMonitor) ----
#ifndef BMO_BATTERY_LOW_PCT
#define BMO_BATTERY_LOW_PCT     20    // ниже — тройной сигнал "пора заряжать" (не чаще раза в 10 мин)
#endif

// ---- Ночные часы (вместо гашения экрана) и будильники ----
#ifndef BMO_NIGHT_START_H
#define BMO_NIGHT_START_H       0     // с этого часа (включительно)
#endif
#ifndef BMO_NIGHT_END_H
#define BMO_NIGHT_END_H         7     // до этого часа (не включая) — ночная яркость часов
#endif
#ifndef BMO_NIGHT_CLOCK_PCT
#define BMO_NIGHT_CLOCK_PCT     50    // ночная яркость часов, % (меняется и в меню, NVS)
#endif
#ifndef BMO_ALARM_RING_MIN
#define BMO_ALARM_RING_MIN      5     // будильник звонит максимум столько минут
#endif

// Зеркало (BMO_PROJECT.md раздел 18): BMO_BTN_LONG_MS 800 (долгое нажатие),
// BMO_BTN_REPEAT_DELAY_MS 400 и BMO_BTN_REPEAT_PERIOD_MS 160 (автоповтор крестовины),
// BMO_MENU_TIMEOUT_S 30 (меню закрывается само), BMO_BATTERY_LOW_PCT 20.

// ---- Длительности ОДНОГО прохода каждой анимации (мс) ----
// Из таблицы пользователя; прошивка по ним возвращает лицо в neutral после одного прохода.
#ifndef BMO_DUR_IDLE_MS
#define BMO_DUR_IDLE_MS         3350
#endif
#ifndef BMO_DUR_LISTENING_MS
#define BMO_DUR_LISTENING_MS    1760
#endif
#ifndef BMO_DUR_THINKING_MS
#define BMO_DUR_THINKING_MS     2100
#endif
#ifndef BMO_DUR_SPEAKING_MS
#define BMO_DUR_SPEAKING_MS     1100
#endif
#ifndef BMO_DUR_SLEEP_MS
#define BMO_DUR_SLEEP_MS        7200
#endif
#ifndef BMO_DUR_ERROR_MS
#define BMO_DUR_ERROR_MS        1000
#endif
#ifndef BMO_DUR_JOY_MS
#define BMO_DUR_JOY_MS          3290
#endif
#ifndef BMO_DUR_AWKWARD_MS
#define BMO_DUR_AWKWARD_MS      1820
#endif
#ifndef BMO_DUR_SAD_MS
#define BMO_DUR_SAD_MS          1760
#endif
#ifndef BMO_DUR_SMILE_CALM_MS
#define BMO_DUR_SMILE_CALM_MS   3200
#endif
#ifndef BMO_DUR_YAWN_MS
#define BMO_DUR_YAWN_MS         3670
#endif
#ifndef BMO_DUR_PLEASED_MS
#define BMO_DUR_PLEASED_MS      3600
#endif
#ifndef BMO_DUR_SMILE_LIGHT_MS
#define BMO_DUR_SMILE_LIGHT_MS  3000
#endif
#ifndef BMO_DUR_LAUGH_MS
#define BMO_DUR_LAUGH_MS        1320
#endif
#ifndef BMO_DUR_GREET_MS
#define BMO_DUR_GREET_MS        1200
#endif
#ifndef BMO_DUR_PONDERING_MS
#define BMO_DUR_PONDERING_MS    800
#endif

#endif  // BMO_ANIM_CONFIG_H
