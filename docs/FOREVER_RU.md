# WoW Forever на 3DS — план и шаг 1 (пробы)

WoW: Forever (Classic 1.60.1, выход 4.11.2026) — современный клиент Classic. Частные серверы — форк TrinityCore
(`advocaite/TrinityCore`, ветка `forever`; пример — `forever_docker`). С клиентом 1.12 они не совместимы: другой вход,
другой мировой протокол и другие файлы данных. Наш клиент от WoWee не зависит; справочник — исходники форка.

## Что уже сделано (шаг 1, `net/forever/`)
- `w3dfprobe` — вход как клиент 1.60.1:
  - REST `POST /bnetserver/login/` (JSON-форма с e-mail и паролем) → билет `TC-…`; при неудаче HTTPS пробует HTTP;
  - Battle.net RPC по TLS (mbedTLS 2.28): кадр = u16 BE длина заголовка + `bgs.protocol.Header` + сообщение;
    `ConnectionService.Connect` (0x65446991/1), `AuthenticationService.Logon` v1 (0x0DECFC01/1) с билетом →
    `AuthenticationListener.OnLogonComplete` (0x71240E35/5); `GameUtilities` (0x3FC1274D): `ClientRequest` (1) с
    `Command_RealmListTicketRequest_v1_b9` (32-байтовый секрет клиента), `GetAllValuesForAttribute` (10) — подрегионы,
    `Command_RealmListRequest_v1_b9` (zlib-JSON), `Command_RealmJoinRequest_v1_b9` → билет, адрес мира, секрет сервера;
  - мир: строки-приветствия V2, пакет = u32 размер + 12 байт тега AES-GCM + (u32 опкод + данные);
    `SMSG_AUTH_CHALLENGE` → `CMSG_AUTH_SESSION`; ключ сессии 40 байт (HMAC-SHA512 + генератор SHA512), ключ шифрования
    32 байта; `SMSG_ENTER_ENCRYPTED_MODE` (подпись Ed25519 не проверяем) → ACK, AES-256-GCM с IV = счётчик пакетов +
    "SRVR"/"CLNT"; `SMSG_AUTH_RESPONSE` → `CMSG_ENUM_CHARACTERS`; сжатые пакеты — один raw-deflate поток;
  - опкоды Classic: `tools/forever/gen_opcodes.py` переводит таблицы форка (сдвиг групп для сборок 70291+) в
    `net/forever/fopcodes.inc`; ключ сборки для дайджеста неизвестен — серверы его не проверяют (`SkipBuildAuthKeyCheck`).
- `w3dfprobe` после входа точно разбирает Classic 1.60 `CharacterInfo` (GUID, имя/фамилия, класс/раса/уровень,
  карта/зона, кастомизация и почтовые ограничения), отвечает на `SMSG_TIME_SYNC_REQUEST` и передаёт
  `SMSG_UPDATE_OBJECT` в `fupdate`, а не просто пишет сырые байты.
- `w3dfdata` — данные клиента: CASC (CascLib, MIT), DB2 WDC3/4/5 (inline / bit-packed / common / pallet, строки,
  список ID), WDT с MAID (FileDataID тайлов), ADT root/_obj0/_tex0, M2 с MD21/SFID/TXID/AFID, корень WMO.
- Тесты: `net/tests/run_forever.sh` — проба против `forever_fake.py` (REST + RPC с настоящими protobuf-описаниями форка
  `data/forever_bnet.desc` + мир с независимо написанным выводом ключей, AES-GCM, точным `CharacterInfo`, time sync и
  `UPDATE_OBJECT`), `forever_character_test` (раскладка, обрезание, GUID), `forever_update_test` (28 реальных пакетов
  Northshire) и `forever_data_test` (синтетические WDC5/WDT/ADT/M2). Полный конвертер на настоящих данных Forever ещё
  не проверен.

Проверено 2026-11-25: `FOREVER PROBE: PASS`, `FOREVER CREATE + ENTER: PASS`, `FOREVER UPDATE: PASS`
(59 units, 49 game objects, 69 values blocks из реального захвата), `FOREVER CHARACTER: PASS`,
`FOREVER DATA: 19 checks, 0 failed`. Парсеры персонажей и update-объектов также прошли ASan/UBSan в WSL.

## Клиент 70888 и 3DS

- Клиент полностью установлен: `E:\_classic_beta_\_forever_\Wow.exe` имеет версию `1.60.1.70888`,
  продукт `wowf`; build key `0597e74b01a3f779d849ffe9b3270196`.
- `fnet` собран под devkitARM: на 3DS используется `w3n::TcpSocket` + собственные BIO mbedTLS,
  аппаратный entropy через `w3n::randomBytes`, `w3n::nowMs`; на PC прежний путь не изменён.
- Добавлен `fclient`: worker thread, отмена, REST/Battle.net, список реалмов, список персонажей,
  выбор конкретного 128-битного GUID и остановка сразу после `SMSG_LOGIN_VERIFY_WORLD`.
- В glue-экране появился режим `Forever 1.60`; вход подтверждается сообщением и файлами
  `sdmc:/3ds/w3dproto/forever_world.txt` / `forever_probe.txt`. Игровой `GameSession` пока не
  подключается: у Forever другая модель объектов.
- Offline отложен и не трогается. Вместо полного `w3dproto.elf` собрана отдельная программа
  `proto3ds/forever_smoke/forever_smoke.3dsx` (~709 KB): она не включает offline-исходники и
  проверяет реальный вход на сервер без игровых паков.

Живой захват 70888 (пароль вводится скрыто в консоли):

```text
w3dfprobe.exe eu.logon.foreverwow.biz <email> --build 70888 --auth-key 0597e74b01a3f779d849ffe9b3270196 --stay 20 --out forever_70888.txt --log forever_70888.fwl
```

Проверка на 3DS/эмуляторе: скопировать `forever_smoke.3dsx` в `sdmc:/3ds/w3dproto/`, запустить,
ввести сервер, e-mail и пароль. Программа сама выберет первый реалм и первого персонажа. Результат
и сетевой лог: `sdmc:/3ds/w3dproto/forever_smoke.txt`; успех — строка `WORLD CONFIRMED`.

## Дальше (после отчётов проб)
1. Сеть: перенести проверенный PC-путь в `net/` клиента 3DS (mbedTLS под ARM): REST/Battle.net, AES-GCM,
   точный `CharacterInfo`, time sync, вход в мир (`CMSG_PLAYER_LOGIN`, второе соединение `SMSG_CONNECT_TO`) и
   `UPDATE_OBJECT`; затем движение, чат и остальные поля объектов.
2. Конвертер: вход CASC вместо MPQ, DB2 вместо DBC (раскладки — WoWDBDefs), ADT из трёх файлов, M2 с внешними
   .skin/.anim, WMO по FileDataID, листфайл для имён. Формат паков 3DS не меняется.
3. Новое содержимое (Скайборны, новые зоны, коллекции, достижения).
