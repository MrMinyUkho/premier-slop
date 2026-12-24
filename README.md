# premier-slop

Быстрый видеоплеер для Windows со встроенным простым редактором: обрезка, вырезка, громкость по дорожкам с точками и экспорт в MP4 (H.264, HEVC, AV1) на видеокарте или процессоре. Можно сохранить только звук в M4A или MP3. Если менялся только звук, видео копируется без перекодирования. Области кадра можно скрыть заливкой, размытием или пикселями, в том числе движущиеся.
Цели, архитектура и журнал решений: [AGENTS.md](AGENTS.md).

## Скачать

Готовая программа для Windows x64 лежит в [релизах](https://github.com/MrMinyUkho/premier-slop/releases): распакуйте архив целиком и запустите `premier-slop.exe`.

## Сборка

Нужны Visual Studio или Build Tools с C++, CMake 3.28+ и Ninja.

```powershell
.\bootstrap.ps1
scripts\build.ps1 -Test
```

`bootstrap.ps1` скачивает зависимости (около 140 МБ), сверяет SHA-256 и настраивает сборку. Программа появится в `build\release\premier-slop.exe`. `scripts\package.ps1` собирает архив для релиза.

На Linux есть `./bootstrap.sh`, но собрать программу там пока нельзя: не написан слой `src/platform`.

## Запуск

```powershell
build\release\premier-slop.exe video.mp4
```

- `--register` добавляет плеер в список программ Windows для видео, `--unregister` убирает.
- `--edit` сразу открывает редактор.
- `--bench` замеряет скорость и закрывается.
- `--mpv имя=значение` передаёт параметр libmpv.

Настройки и лог лежат в `%LOCALAPPDATA%\premier-slop`. Клавиши перечислены в разделе 5 файла AGENTS.md.

## Лицензия

GPLv3, см. [LICENSE](LICENSE).
