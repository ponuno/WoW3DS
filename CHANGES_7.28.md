# 7.28 — геймплейные фиксы из VitaWoW

Портированы только исправления игровой логики из `drugpilled/VitaWoW` (ветка после 17.11.2026).
Графика, управление, UI, оффлайн-режим и всё Vita-специфичное не переносились.

## Запуск

- Убран авто-старт оффлайна по файлу `sdmc:/3ds/w3dproto/offline_start.txt`: игра всегда
  запускается в главном меню входа на сервер. Оффлайн остаётся доступен кнопкой **Offline**.

## Зеппелины и транспорт

- **Трансфер без entry**: если `SMSG_TRANSFER_PENDING` не назвал транспорт, но мы стоим на нём,
  а координаты `SMSG_NEW_WORLD` — палубное смещение (|x|,|y|,|z| < 150), entry берётся у известного
  объекта по `transportGuid`. Закрывает падение «с неба» на Booty Bay → Ratchet.
  `net/game.cpp`, `net/game.hpp` (`stats.transportTransfersInferred`).
- **Удержание пассажира после смены континента**: пока у транспорта нет реального пола
  (палубы из `transports.txt` или загруженной коллизии модели), персонаж висит на своём смещении
  и едет вместе с кораблём, без гравитации. Таймаут 30 с, выход по появлению пола.
  `proto3ds/source/main.cpp` (`rideHoldUntil`, `rideHoldFrames`, `rideHeldOnTransport()`).
- **Загрузочный экран** больше не отпускает пассажира только по наличию позы транспорта:
  проверяется настоящий пол (`transportDeck()` / `streamerObjFloorOf`).
- **Палубы лифтов без `S`-прямоугольника**: палуба измеряется по bounds модели
  (`CreatureView::bounds`) или заимствуется у соседнего лифта. Исправляет проваливание
  сквозь лифты Подгорода (display 462). `proto3ds/source/main.cpp` (`transportDeck()`).
- **Тест**: `net/tests/transportworld_test.cpp` — трансфер без entry, но с пассажиром на транспорте.

## Сеть, бой, взаимодействие

- **`CMSG_STANDSTATECHANGE` — u32** (было u8; сервер читал 4 байта и не сажал персонажа).
  Добавлен разбор `SMSG_STANDSTATE_UPDATE` (0x29D). `/sit`, `/sleep`, еда и питьё работают.
- **Auto Shot / Shoot / Throw** — тумблер: повторное нажатие шлёт `CMSG_CANCEL_AUTO_REPEAT_SPELL`;
  сброс при смене цели.
- **Каналы**: `MSG_CHANNEL_START` / `MSG_CHANNEL_UPDATE`, полоса каста не сбрасывается на
  `SMSG_SPELL_GO`; **`SMSG_SPELL_DELAYED`** корректно удлиняет каст (pushback).
- **`SMSG_SPELL_FAILURE`** показывает настоящую причину (`castResultText`), а не всегда «Interrupted».
- **Rested XP** в сообщении о килле: `(+N exp Rested bonus)`.
- **`CMSG_ZONEUPDATE`** при смене зоны — сервер снова знает, где мы.
- **Сброс подземелий**: `/resetinstances` (`/resetdungeons`), `CMSG_RESET_INSTANCES` и ответы
  `SMSG_INSTANCE_RESET[_FAILED]`.
- **Смена entry у существа** (`Creature::UpdateEntry`): объект снова попадает в `created_`,
  клиент перезапрашивает шаблон и модель.
- **Сбор с трупов**: Skinning / Herb / Mine — `canSkin`, `skinVerb`, `skin`,
  `creatureTypeFlags` из `SMSG_CREATURE_QUERY_RESPONSE`. Работает через обычный `interact`.

## Коллизии

- Вода в здании на двух уровнях больше не «поднимает» нижний уровень (каналы Подгорода).
  `proto3ds/source/streamer.cpp`.
- Фенрис (Silverpine): у рампы игнорируются M2-стены (`g_w3dWallSkipM2`),
  полы остаются. `common/w3d_collision.h`, `proto3ds/source/streamer.cpp`.
- Хулл коллизии модели зажимается в её нарисованные bounds (+5 см) — уходят невидимые стены
  от балок и перил. `converter/src/model.cpp`; нужен перегон моделей новым `w3dconv`.

## Сборка

- Добавлена недостающая реализация `World::handleGroupChat` (`/p invite`, `/p kick`, `/p group`)
  в `net/offline/party_brain.cpp`: без неё текущее дерево не линковалось.
- Проверено: изменённые `net/*`, `main.cpp`, `streamer.cpp` собираются devkitARM без предупреждений;
  `make -C proto3ds` проходит до линковки и собирает `.elf`.
- Собраны CIA:
  - `proto3ds/w3dproto.cia` — основной, режим памяти 178 МБ (New 3DS), ставится через FBI на SD-карту;
  - `proto3ds/w3dproto-124.cia` — режим 124 МБ, отдельный title id, ставится рядом как запасной вариант.
- Игровые данные в CIA не входят: конвертированный мир по-прежнему лежит на SD в `sdmc:/3ds/w3dproto/`.

## Не переносилось

Погода, день/ночь, тени, god rays, DXT, HLOD v3, MCSH, дальние оболочки; управление, тач,
раскладки; UI (чтение книг, перемещение по сумкам, выбор предмета для Disenchant, трекинг,
Unstuck, окно заклинаний, gossip-порядок); оффлайн (travel, квесты, подземелья, компаньоны,
`/export`, форматы пакетов и save); платформенный код Vita.
