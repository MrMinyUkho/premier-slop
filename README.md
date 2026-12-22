# premier-slop

Быстрый видеоплеер для Windows, в который будет встроен простой редактор роликов. Сейчас готов режим просмотра.
Цели, архитектура и журнал решений: [AGENTS.md](AGENTS.md).

## Сборка

Нужны Visual Studio или Build Tools с C++, CMake 3.28+ и Ninja.

```powershell
.\bootstrap.ps1
scripts\build.ps1 -Test
```

`bootstrap.ps1` скачивает зависимости (около 140 МБ), сверяет SHA-256 и настраивает сборку. Программа появится в `build\release\premier-slop.exe`.

На Linux есть `./bootstrap.sh`, но собрать программу там пока нельзя: не написан слой `src/platform`.

## Запуск

```powershell
build\release\premier-slop.exe video.mp4
```

- `--register` добавляет плеер в список программ Windows для видео, `--unregister` убирает.
- `--bench` замеряет скорость и закрывается.
- `--mpv имя=значение` передаёт параметр libmpv.

Настройки и лог лежат в `%LOCALAPPDATA%\premier-slop`. Клавиши перечислены в разделе 5 файла AGENTS.md.

## Лицензия

GPLv3, см. [LICENSE](LICENSE).
