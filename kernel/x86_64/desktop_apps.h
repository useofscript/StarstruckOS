#ifndef STARSTRUCK_DESKTOP_APPS_H
#define STARSTRUCK_DESKTOP_APPS_H

#include <stdint.h>

/*
 * The desktop's apps by id (1-8, as in desktop_manager.h): the name the
 * taskbar and start menu show, and the start menu's short line under it.
 * In a header so the renderer and the layout share one list without
 * linking each other.
 */
#define STARSTRUCK_DESKTOP_APPS 8U

static inline const char *starstruck_desktop_app_title(uint32_t app)
{
    static const char *const titles[STARSTRUCK_DESKTOP_APPS] = {
        "Files", "Browser", "Terminal", "App Store",
        "Settings", "Task Manager", "Calculator", "Notepad"
    };
    return app >= 1U && app <= STARSTRUCK_DESKTOP_APPS ? titles[app - 1U] : "";
}

static inline const char *starstruck_desktop_app_note(uint32_t app)
{
    static const char *const notes[STARSTRUCK_DESKTOP_APPS] = {
        "Browse your files", "Open web pages", "Run commands",
        "Get more apps", "Change how your PC works", "See running apps",
        "Do sums", "Write a quick note"
    };
    return app >= 1U && app <= STARSTRUCK_DESKTOP_APPS ? notes[app - 1U] : "";
}

#endif
