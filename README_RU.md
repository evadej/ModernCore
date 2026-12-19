<div align="center">

# ModernCore

**Direct3D 11.1 GPU-driven рендер и развязка тикрейта для GTA: San Andreas**  
Для **GTA:SA 1.0 US и SA-MP** (`ModernCore 1.2`, автор: Softik Inquisitor)

[![Telegram](https://img.shields.io/badge/Telegram-@softik__inquisitor-26A5E4?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/softik_inquisitor)
[![YouTube](https://img.shields.io/badge/YouTube-@softikq-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/@softikq)
[![Discord](https://img.shields.io/badge/Discord-%D0%91%D0%B0%D0%B3%D0%B8%20%D0%B8%20%D0%BF%D0%BE%D0%B4%D0%B4%D0%B5%D1%80%D0%B6%D0%BA%D0%B0-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/a9tQ66UfpX)

[![Скачать ранний билд](https://img.shields.io/badge/%D0%A0%D0%B0%D0%BD%D0%BD%D0%B8%D0%B9%20%D0%B1%D0%B8%D0%BB%D0%B4-%D0%A1%D0%BA%D0%B0%D1%87%D0%B0%D1%82%D1%8C%20%D0%B0%D0%BA%D1%82%D1%83%D0%B0%D0%BB%D1%8C%D0%BD%D1%8B%D0%B9-2EA043?style=for-the-badge&logo=githubactions&logoColor=white)](https://xkumorio.github.io/ModernCore/ModernCore%28tg%20%40softik_inquisitor%29.asi)

**Создано сообществом**

<p align="center">
  <a href="https://github.com/xKumorio"><img src="./.github/community/xKumorio.svg" alt="@xKumorio" width="104" height="94"></a>
  <a href="https://github.com/lamajey"><img src="./.github/community/lamajey.svg" alt="@lamajey" width="104" height="94"></a>
  <a href="https://github.com/arsum22"><img src="./.github/community/arsum22.svg" alt="@arsum22" width="104" height="94"></a>
  <a href="https://github.com/ShiroKSH"><img src="./.github/community/ShiroKSH.svg" alt="@ShiroKSH" width="104" height="94"></a>
  <a href="https://github.com/devodrag"><img src="./.github/community/devodrag.svg" alt="@devodrag" width="104" height="94"></a>
</p>

<br>

<a href="https://www.youtube.com/watch?v=_a0-gudJoJQ">
  <img src="./.github/youtube_preview.jpg" alt="Смотреть обзор ModernCore на YouTube" width="760">
</a>

[**▶ Смотреть на YouTube**](https://www.youtube.com/watch?v=_a0-gudJoJQ)

[**English**](./README.md) | **Русский**

</div>

## Native D3D9 для Wine и старых видеокарт

В секции `[ModernCore]` файла `ModernCore.ini` задайте `NativeD3D9=1` и `Telemetry=0`. Перезапустите игру. При `NativeD3D9=0` плагин сначала пробует D3D11 и автоматически переходит на D3D9 при ошибке инициализации. Для Wine достаточно wined3d. Ссылка на ранний билд выше ведёт к исходному проекту. Для этого режима нужна сборка ветки `native-d3d9`.

На GTA SA 1.0 US работают совместимые CPU-патчи, WorldPriorityBudget, SubtickEngine и обработка коротких кликов Raw Input. Штатная окклюзия сохраняется. GPU-повтор, Hi-Z, HBAO, WorldTextGpu и меню ModernCore отключены. В `ModernCore.log` смотрите результаты установки отдельных хуков и строки `Native D3D9 STAT`. Счётчик `fullIdle` показывает частоту полных циклов игры, `simOnly` учитывает дополнительные шаги физики. Значение `target` задаёт цель.

В режиме D3D9 автоотчёты выключены. При переходе со старого INI на версию 23 прежнее автоматическое согласие сбрасывается. На D3D11 отправку можно явно включить через `Telemetry=1`. Игровые хуки живут до завершения процесса. Для обновления или удаления ASI полностью закройте игру.


---

## Что это вообще такое

GTA: San Andreas вышла в 2004 году, работает в одном потоке процессора и на старом DirectX 9. В людных местах или на большом капте видеокарта простаивает на 10-15%, пока одно ядро захлёбывается от 2000 draw call'ов за кадр, костылей эмуляции DX9 в Windows 10/11 и софтовой PS2-окклюзии. А если каким-то чудом выжать 300+ FPS, начинает ломаться физика, плавание и тормоза машин, потому что логика игры намертво привязана к кадрам (1 кадр = 1 тик).

**ModernCore** - это отдельный `.asi` плагин (53 000+ строк на C++20 и HLSL) для **GTA:SA 1.0 US и SA-MP**, который полностью пересаживает игру на Direct3D 11.1, разделяет симуляцию мира и рендер, а батчинг геометрии и отсечение невидимых объектов переносит на видеокарту.

Никакого сжатия текстур в мыло, никакого вырезания карты и **никакого фреймгена**. Каждый кадр из 1500-3000+ FPS - это честная 3D-картинка со свежим поворотом мыши на 1000 Гц и GPU-интерполяцией машин, колёс, скинов и частиц.

---

## Замеры

Снято на обычных сборках с нормальной графикой:

| Сценарий / Железо | Обычная GTA:SA | С ModernCore | Что изменилось |
| :--- | :---: | :---: | :--- |
| **SA-MP капт / PvP (+C)** | ~200-300 FPS | **2500+ FPS** | Ровные переходы прицела, чёткий фаст +C |
| **Людный спавн / плотный город** | 220 FPS | **1500 FPS** | ~6.8x прирост на том же самом месте |
| **Слабый ПК (город)** | ~200 FPS (дропы до 50) | **500-680 FPS** (пик 824) | **1% Low: 50 -> 380 FPS**, фризы ушли |
| **MacBook в Parallels VM (4 vCPU, 4 ГБ ОЗУ, 2K)** | Слайд-шоу | **160-230 FPS** | Работает на виртуальной GPU (FL 11.0) |
| **Время кадра движка vs потолок Windows** | 4-15 мс | **0.05 мс движок** (~20 000 FPS) | Упор в системный `DXGI Present` (~0.20 мс) |

---

## Как это устроено

### DirectX 9 -> Direct3D 11.1 (`D3D9Bridge`)
Перехватывает `Direct3DCreate9` на старте и переводит GTA:SA, RenderWare, SA-MP, ImGui и моды на D3D11.1.
- Мгновенный Alt+Tab на DXGI `FLIP_DISCARD`, поддержка tearing, Borderless и Exclusive Fullscreen (`/mc fse`).
- Прямой рендер в backbuffer без лишних копирований кадра.
- Транспилятор старых D3D9 SM 1.x/2.0/3.0 шейдеров в HLSL/DXBC на лету с кэшем на диске (кастомные шейдеры и туман работают корректно).

### Развязка мира и GPU-интерполяция
Принцип как в Minecraft и CS2:
- **Sim-поток (30-100 Гц, настраивается):** крутит физику, машины, плавание, анимации и SA-MP в тех тиках, под которые игра делалась в 2004 году. Ничего не ломается.
- **Render-поток (без лимита):** между тиками физики честно перерисовывает 3D-мир со свежим углом мыши и GPU-интерполяцией транспорта, колёс, педов и частиц.
- **World2D-репроекция:** 2D-проецируемые ImGui/`mimgui` ники и 3D-тексты не отстают от камеры при резких фликах на 1000+ FPS.

### Мышь 1000 Гц (RawInput) и +C (`SubtickEngine`)
- Пассивный поток RawInput читает мышь напрямую с сенсора на 1000-8000 Гц без конфликтов с `dinput8` и другими плагинами.
- Пересчитанная математика переходов `mode 4 <-> mode 53` держит расхождение камеры и пули в пределах ~1-2 см на 30 метрах.
- Отдельный высокочастотный режим для +C (`/mc cbug 100..1000`) и адаптивный pacing очереди GPU, чтобы прицел не «плавал» при упоре в видеокарту.

### GPU-driven Retained рендер и Hi-Z отсечение
- **Super-Bucket Mega-Draw:** перехватывает дома, авто, скины и Im3D (воду, тени, короны) прямо из RenderWare в общий GPU Mega-Buffer и пул `Texture2DArray`. Вместо ~2000 draw call'ов уходят пару десятков пачек.
- **2-pass GPU Hi-Z culling:** заменяет древнюю PS2-окклюзию на compute-пирамиду глубины на видеокарте, выкидывая 60-80% скрытых за домами объектов ещё до отрисовки.
- **Кэш 2D HUD, GPU-атлас шрифтов и Command Lists:** чат и 3D-тексты рендерятся через GPU-атлас, статичный HUD кэшируется, а DX11 Command Lists проигрываются за ~0.1-0.3 мс CPU на кадр.

### SSE2 и чистка CPU-тормозов
- Переписал самую тяжёлую математику GTA (коллизии треугольников/боксов/сфер/LOS, `CMatrix`, тригонометрию, векторы RenderWare, `Slerp`/`HAnim`) на 4-канальный **SSE2**.
- Заменил линейный перебор моделей на O(1) хеш-таблицу, добавил кэш статических теней, динамическое расширение пула `CReferences` и кэш реестра `dsound`.

### Встроенный DX11 HBAO и адаптивная фильтрация
- Нативный Ambient Occlusion (`/mc ao 0|1|2`) работает на **NVIDIA, AMD и Intel** без костылей NVIDIA Profile Inspector, учитывает туман и не просвечивает сквозь интерфейс.
- Адаптивная анизотропная фильтрация держит 8x AF на нормальных картах и мягко снижается на слабых видюхах и встройках.

---

## Установка и управление

1. Скачай официальный **`ModernCore(tg @softik_inquisitor).asi`** из [GitHub Releases](https://github.com/xKumorio/ModernCore/releases) и закинь в папку с GTA:SA 1.0 US / SA-MP (рядом с `gta_sa.exe`).
   Все официальные релизы собираются автоматически на **GitHub Actions** прямо из этого кода с включённым **Immutable Releases**, **SHA-256** и криптографической подписью **SLSA build provenance** (после публикации бинарник невозможно подменить, а происхождение проверяется через `gh attestation verify`).
   - **Ранний актуальный билд (с последнего коммита в `main`):** [Прямое скачивание (`ModernCore-dev.zip`)](https://nightly.link/xKumorio/ModernCore/workflows/ci/main/ModernCore-dev.zip) или в [GitHub Actions CI](https://github.com/xKumorio/ModernCore/actions/workflows/ci.yml).
2. Запусти игру. В папке создаются только два файла: `ModernCore.ini` и `ModernCore.log`.
3. Нажми **`F12`** в игре для открытия меню настроек.

### Команды в чате

| Команда | Что делает |
| :--- | :--- |
| `/mc` | Список команд в чате |
| `/mc fps <0 \| 10-10000>` | Лимит FPS рендера (`0` = без лимита) |
| `/mc tick <0 \| 20-1000>` | Тикрейт мира (`100` дефолт, `60-100` под PvP/капты, `0` = классика 1:1) |
| `/mc cbug <0 \| 100-1000>` | Тики +C пешком с оружием (`0` = выкл) |
| `/mc ao <0 \| 1 \| 2>` | Встроенный DX11 Ambient Occlusion (`0` выкл, `1` средний, `2` высокий) |
| `/mc cam [0 \| 1]` | 0ms RawInput камера + GPU-интерполяция движения |
| `/mc fse [0 \| 1]` | Переключить Exclusive Fullscreen |
| `/mc hud` | Показать/скрыть оверлей (`F12`) |
| `/mc lang [ru \| en]` | Переключить язык меню, чата и INI |
| `/mc debug [сек] [описание]` | Снять подробный дебаг и отправить репорт |
| `/mc reset` | Сбросить настройки |

---

## Сборка из исходников

Нужна **Visual Studio 2022** с **x86 Win32 C++** тулсетом.

```bat
build.bat           :: online-сборка -> build\ModernCore.asi
build.bat offline   :: offline-сборка -> build\offline\ModernCore(tg @softik_inquisitor).asi
```

Собирается с `/W4 /WX /GR- /EHs-c-`.

```text
src/
  core/      конфиг, логи, boot sentinel, авто-деградация (L0-L5), хуки SA-MP, профайлер
  gfx/       D3D9Bridge, D3D11.1 executor, транспилятор шейдеров, Mega-Draw, Hi-Z, HBAO, кэш HUD
  input/     поток RawInput 1000 Гц, орбита камеры и математика переходов прицела
  retained/  перехват RenderWare (здания, авто, скины, Im3D, World2D-якоря)
  sim/       decoupled loop, subtick, SSE2 математика, O(1) хеш моделей, CPU-оптимизации
  ui/        внутриигровое меню F12 и D3D11 HUD-оверлей
```

---

## Частые вопросы

**Что официально поддерживается?**  
Только **GTA: San Andreas 1.0 US** и **SA-MP (0.3.7 R1-R5, 0.3.DL)**. Всё остальное (сторонние кастомные лаунчеры и переделанные клиенты) - на свой страх и риск: может заработать, а может и нет, гарантий нет. Работает на NVIDIA, AMD, встройках Intel и macOS Parallels/CrossOver (D3D11 FL 11.0+).

**На 1500-3000 FPS сломаются плавание, тормоза машин или физика?**  
Нет. Физика мира крутится в 30-100 Гц, а рендер идёт отдельно без лимита. Плавание, машины и анимации работают штатно.

**Это фреймген (DLSS / Lossless Scaling)?**  
Нет. Никакой нейросети, мыла и задержки на мышке. Каждый кадр честно рисуется в 3D на Direct3D 11.1.

**За это могут забанить?**  
Нет. Спидхака, аима и ускорения анимаций нет, скорость персонажа и физика ванильные. Сделано Softik Inquisitor (создатель [`@sampAntistealerBot`](https://t.me/sampAntistealerBot)).

**Нашёл баг или краш?**  
Пропиши в игре `/mc debug 30` и скинь номер репорта или `ModernCore.log` в наш [Discord](https://discord.gg/a9tQ66UfpX).

---

## Лицензия и авторские права

**Copyright (c) 2026 Softik Inquisitor.** Лицензия [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/deed.ru).

Можно свободно пользоваться, копировать, изменять и распространять ModernCore, а также свои сборки и форки, при трёх условиях:

- **Указание авторства (BY):** укажи *«ModernCore by Softik Inquisitor»* со ссылкой на этот репозиторий и лицензию, и отметь, что ты изменил;
- **Некоммерческое использование (NC):** нельзя использовать в коммерческих целях (платные сборки, монетизируемые сервера и лаунчеры, коммерческие продукты);
- **На тех же условиях (SA):** всё, что сделано на основе ModernCore, выпускается под той же лицензией CC BY-NC-SA 4.0.

Коммерческую лицензию для серверов, лаунчеров и студий можно получить у автора в [Telegram](https://t.me/softik_inquisitor) или [Discord](https://discord.gg/a9tQ66UfpX). Полный текст в файле [LICENSE](./LICENSE).

---

<div align="center">

[![Telegram](https://img.shields.io/badge/Telegram-@softik__inquisitor-26A5E4?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/softik_inquisitor)
[![YouTube](https://img.shields.io/badge/YouTube-@softikq-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/@softikq)
[![Discord](https://img.shields.io/badge/Discord-%D0%91%D0%B0%D0%B3%D0%B8%20%D0%B8%20%D0%BF%D0%BE%D0%B4%D0%B4%D0%B5%D1%80%D0%B6%D0%BA%D0%B0-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/a9tQ66UfpX)

</div>
