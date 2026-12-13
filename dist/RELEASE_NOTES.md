## Изменения в v0.2.2

- **Протокол обновлён до Release 91 / Harness 94** (native ABI **3**, UI API **4**): добавлена привязка запросов процедурного мира к конкретной нативной инкарнации (per-incarnation scope fencing), чтобы повторная загрузка тех же координат не путалась со старыми снимками.
- **Синхронизация предметов окружения включена в публичном Release:** предметы на столах, полках и на полу в зданиях, барах, магазинах и руинах синхронизируются по регионам вместе с подбором (в том числе при приходе в новые локации).
- **Исправлен рассинхрон предметов и раздевание NPC в новых локациях:**
  - при усыновлении (`proxy ADOPT`) торговцев в новых локациях больше не вызывается `detachFromTownAI`, из-за которого менялся нативный хэндл бармена и ломалась привязка предметов на столах (`capture-group-rows`);
  - пустые проекции `ShopTrader` у кочевников и охраны бара больше не применяются к личному инвентарю живых стоящих NPC и не снимают с них одежду и оружие; перепись лута с тел ограничена только поверженными/мёртвыми NPC.
- **Региональная синхронизация процедурных кроватей:** полный региональный каталог с проверкой типа, координат, полного кватерниона, этажа, родителя, владельца и состояния; защищённые сохранённые/построенные кровати не удаляются.
- **Сейвы, инвентарь и замки:** исправлен выход из паузы после загрузки сейва, усилены проверки целостности транзакций инвентаря и снимков, идентификации выброшенных предметов, устойчивости замков и разделения готовности сети и мира.
- **Транспорт и F2:** сохранены прямой зашифрованный UDP по `IP:port` (без ключей, паролей и allow-листов), Steamworks P2P без скрытого переключения на UDP, отдельный сетевой worker и лимит **HOST + 3 JOIN**.

## Принятые игровые исправления (включая v0.2.1)

- **Добыча меди:** забор ресурса из выходного слота согласуется между HOST/JOIN; гонка за последнюю единицу обрабатывается авторитетно, без выдачи двум участникам.
- **Перенос на спальник:** после переноса другим игроком уложенный персонаж сохраняет лежачее состояние, а не самопроизвольно встаёт через несколько секунд.
- **Торговля в обе стороны:** покупки и продажи клиента обновляют ассортимент у остальных участников. При перетаскивании передаётся выбранное количество; подтверждение HOST защищено от повторной оплаты и потери остатка стака. Покупка по ПКМ сохранена.
- **Общий замок:** взлом и повторное запирание одного и того же объекта согласуются между HOST/JOIN. Состояние повторно применяется после возвращения в участок и переподключения.

## Установка и совместимость

**Скачивайте [`KenshiCoop-kit.zip`](https://github.com/kotetsyy/KenshiCoop4up/releases/download/v0.2.2/KenshiCoop-kit.zip).** Полностью закройте Kenshi и скопируйте папку `KenshiCoop` в `<Kenshi>\mods\` с заменой файлов. Нужен RE_Kenshi. Сохраните конфиг и сейвы.

**Переход с v0.2.0 и 0.1.x — вручную полным комплектом на всех машинах.** Старый updater не принимает ABI 3. Не смешивайте DLL разных версий: **v0.2.2** (протокол 91) несовместима с v0.2.1 (протокол 82) и более ранними версиями.

В архиве ровно шесть файлов: `KenshiCoop.dll`, `KenshiCoopUI.dll`, `KenshiCoopNetSteam.dll`, `KenshiCoopNetUDP.dll`, `KenshiCoop.mod` и `RE_Kenshi.json`. Отдельные DLL в релизе предназначены для автообновления уже совместимой ABI 3 версии; для ручной установки используйте ZIP.

## Важно про открытый UDP

Любой, кто может достучаться до UDP-порта хоста, сможет занять свободное место. Личность UDP-участника не проверяется; шифрование не обеспечивает защиту от подмены посредником. Если нужна подтверждённая Steam identity, выбирайте Steam. Для подключения через интернет по прямому IP по-прежнему может требоваться проброс порта; обход NAT/CGNAT не добавлен.

## Оставшиеся ограничения и известные проблемы

- Если клиент уходит в дальнюю локацию один (регион не загружен у хоста), предметы окружения этой зоны синхронизируются после того, как зона прогрузится у хоста.
- В свежесгенерированных, ранее не посещённых зонах случайная стартовая экипировка живых стоящих NPC может отличаться между хостом и клиентом, пока NPC не будет сбит с ног/убит (после этого лут выравнивается по хосту).
- Нативный live-импорт отсутствующих NEST-корней в публичный Release не включён; в очень плотных городах действуют лимиты переписи (до 1024 предметов окружения, 96 контейнеров, 64 торговцев, 32 тел в радиусе 400 м).
- Периодический рассинхрон вражеских NPC, двухаккаунтный Steam P2P и сессии на 3–4 игроков не сертифицированы.
<details><summary>English</summary>

v0.2.2 updates the wire protocol to **Release 91 / Harness 94** (native ABI **3**, UI API **4**) with per-incarnation procedural scope fencing, **public Release environment-item synchronization** (tables, shelves, floors, and pickups across regions including newly visited locations), regional procedural bed reconciliation with protected saved/player-built beds, save-resume fixes, and hardened inventory snapshot/transaction and lock-authority guards.

New-location fixes prevent `detachFromTownAI` on adopted traders from breaking bar-item owner handles (`capture-group-rows`), keep empty `ShopTrader` projections from stripping living non-player NPCs (caravan/bar guards), and restrict corpse-loot census to downed/dead actors. Direct UDP (`IP:port` only), GNS encryption, HOST + 3 JOIN, world-load readiness and Steam identity authentication remain; there is no ENet or silent transport fallback.

Accepted gameplay fixes carried forward include authoritative copper pickup and last-item contention, persistent sleeping-bag occupancy after another player carries and places the character, client merchant buy/sell updates including drag-selected quantities, and shared lock/unlock state across area reloads and reconnects.

**Install the complete six-file `KenshiCoop-kit.zip` manually on every machine with Kenshi closed when upgrading from v0.2.0 or 0.1.x.** Previous updaters reject ABI3. Release protocol 91 and Harness protocol 94 are incompatible with v0.2.1 (protocol 82/83), older builds, and each other. Preserve config and saves; do not mix DLLs.

Reachable UDP peers are not identity-authenticated and can occupy free seats. Encryption does not provide MITM resistance. Internet port forwarding may still be necessary. Known limits: solo client visits to regions not loaded on the host wait for host load; freshly generated living NPC outfits in unvisited zones reconcile once downed/dead; live NEST-root import remains disabled in Release; two-account Steam P2P, 3–4 player sessions, and intermittent hostile-NPC desync remain uncertified.
</details>
