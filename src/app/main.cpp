#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <memory>
#include <string_view>

#include "app/app.h"
#include "app/log.h"

using namespace ps;

static int associations(bool add) {
    std::string error;
    const bool ok = add ? platform::register_associations(error) : platform::unregister_associations(error);
    std::string text;
    if (!ok) text = "Не удалось изменить ассоциации файлов.\n\n" + error;
    else if (add) text = "Плеер добавлен в список программ.\n\nТеперь выберите premier-slop в параметрах Windows: "
                         "они откроются после закрытия этого окна.";
    else text = "Плеер удалён из списка программ.";
    SDL_ShowSimpleMessageBox(ok ? SDL_MESSAGEBOX_INFORMATION : SDL_MESSAGEBOX_ERROR, "premier-slop", text.c_str(), nullptr);
    if (ok && add) platform::open_default_apps_settings();
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {  // SDL converts arguments to UTF-8
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--register") return associations(true);
        if (a == "--unregister") return associations(false);
        if (a == "--bench") options.bench = true;
        else if (a == "--edit") options.edit = true;
        else if (a == "--no-warm-up") options.no_warm_up = true;
        else if (a == "--shot" && i + 1 < argc) options.shot = platform::absolute_path(argv[++i]);
        else if (a == "--mpv" && i + 1 < argc) {
            const std::string kv = argv[++i];
            if (const size_t eq = kv.find('='); eq != kv.npos) options.mpv.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
        }
        else options.file = platform::absolute_path(argv[i]);
    }
    const Settings settings = Settings::load(platform::data_dir() + "/settings.json");

    platform::SingleInstance instance;
    const bool single = settings.single_instance && !options.bench && options.shot.empty();
    App::register_events();
    // SDL_PushEvent needs the event system, so it starts before the channel does.
    if (single) {
        SDL_Init(SDL_INIT_EVENTS);
        if (!instance.claim([](std::string path) { App::post_open(path); }) && instance.forward(options.file)) {
            SDL_Quit();
            return 0;
        }
    }
    // Loading the graphics driver is the longest part of the start, so it goes first. A process that only
    // hands its file over does not get here: it would have to wait for the driver before it can exit.
    std::unique_ptr<platform::WarmUp> warm_up;
    if (!options.no_warm_up) warm_up = std::make_unique<platform::WarmUp>();
    log::init(platform::data_dir() + "/log.txt");
    log::perf("main started");
    log::info("premier-slop, file: {}", options.file);
    int code;
    {
        App app(std::move(options), settings, warm_up.get());
        code = app.run();
    }
    log::shutdown();
    return code;
}
