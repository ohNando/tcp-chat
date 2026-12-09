/* TCP Chat desktop client: Dear ImGui on GLFW + OpenGL 3.
 * C++ only because ImGui is; written like C. */

#include <locale.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <GLFW/glfw3.h>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "ui.h"

static void glfw_error(int code, const char* desc) {
    fprintf(stderr, "GLFW error %d: %s\n", code, desc);
}

/* Reads the back buffer and writes a binary PPM (convert with ImageMagick). */
static bool save_ppm(const char* path, int w, int h) {
    unsigned char* px = (unsigned char*)malloc((size_t)w * h * 3);
    if (!px) return false;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px);
    FILE* f = fopen(path, "wb");
    if (!f) {
        free(px);
        return false;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--) /* OpenGL rows are bottom-up */
        fwrite(px + (size_t)y * w * 3, 1, (size_t)w * 3, f);
    fclose(f);
    free(px);
    return true;
}

/* ---- scripted input, for testing clicks in screenshot mode ----------- */

/* One line of a --script file:
 *   <seconds> move X Y      pointer to X, Y (window pixels)
 *   <seconds> click X Y     move there, press and release the left button
 *   <seconds> wheel DY      scroll the mouse wheel (positive = up)
 *   <seconds> type TEXT     type the rest of the line
 *   <seconds> key NAME      enter or escape */
enum { EV_MOVE, EV_DOWN, EV_UP, EV_WHEEL, EV_TYPE, EV_KEY };
struct ScriptEvent {
    double at;
    int kind;
    float x, y;
    char text[256];
};
static struct ScriptEvent script[256];
static int script_len = 0, script_next = 0;

static void script_add(double at, int kind, float x, float y, const char* text) {
    if (script_len == (int)(sizeof(script) / sizeof(script[0]))) return;
    struct ScriptEvent* e = &script[script_len++];
    e->at = at;
    e->kind = kind;
    e->x = x;
    e->y = y;
    snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
}

static int script_load(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return -1;
    char line[512], verb[16];
    while (fgets(line, sizeof(line), f)) {
        double at;
        int n = 0;
        if (sscanf(line, "%lf %15s %n", &at, verb, &n) < 2) continue;
        char* rest = line + n;
        rest[strcspn(rest, "\r\n")] = '\0';
        float x = 0, y = 0;
        if (!strcmp(verb, "move") && sscanf(rest, "%f %f", &x, &y) == 2) {
            script_add(at, EV_MOVE, x, y, NULL);
        } else if (!strcmp(verb, "click") && sscanf(rest, "%f %f", &x, &y) == 2) {
            script_add(at, EV_MOVE, x, y, NULL);
            script_add(at + 0.02, EV_DOWN, x, y, NULL); /* a frame later, like a real press */
            script_add(at + 0.08, EV_UP, x, y, NULL);
        } else if (!strcmp(verb, "wheel") && sscanf(rest, "%f", &y) == 1) {
            script_add(at, EV_WHEEL, 0, y, NULL);
        } else if (!strcmp(verb, "type")) {
            script_add(at, EV_TYPE, 0, 0, rest);
        } else if (!strcmp(verb, "key")) {
            script_add(at, EV_KEY, 0, 0, rest);
        }
    }
    fclose(f);
    return 0;
}

/* Feeds due events to ImGui (between the backend's NewFrame and ImGui's). */
static void script_run(double elapsed) {
    ImGuiIO& io = ImGui::GetIO();
    while (script_next < script_len && script[script_next].at <= elapsed) {
        const struct ScriptEvent* e = &script[script_next++];
        switch (e->kind) {
            case EV_MOVE: io.AddMousePosEvent(e->x, e->y); break;
            case EV_DOWN: io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); break;
            case EV_UP: io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); break;
            case EV_WHEEL: io.AddMouseWheelEvent(0, e->y); break;
            case EV_TYPE: io.AddInputCharactersUTF8(e->text); break;
            case EV_KEY: {
                ImGuiKey k = !strcmp(e->text, "escape") ? ImGuiKey_Escape : ImGuiKey_Enter;
                io.AddKeyEvent(k, true);
                io.AddKeyEvent(k, false);
                break;
            }
        }
    }
}

static void usage(const char* prog) {
    fprintf(stderr,
            "Usage: %s [--connect host port name [--password pw] [--create]] [--say text] [--settings]\n"
            "          [--emoji] [--dm name]\n"
            "          [--theme id] [--wallpaper id|image]\n"
            "          [--size WxH] [--screenshot out.ppm --wait seconds] [--script file]\n"
            "  --connect     sign in on start-up (never kept: see Settings for that)\n"
            "  --password    the account's password, for --connect\n"
            "  --create      create the account first, for --connect\n"
            "  --say         send a message once joined\n"
            "  --settings    open the settings window on start-up\n"
            "  --emoji       open the emoji picker once joined (for screenshots)\n"
            "  --dm          open a private chat with name once joined (for screenshots)\n"
            "  --theme       system, midnight, daylight, ocean, forest, sunset or lavender\n"
            "  --wallpaper   none, dots, grid, waves, bubbles, aurora, dusk or an image file\n"
            "                (--theme and --wallpaper apply to this run only)\n"
            "  --size        window size, e.g. 1000x680 (the default)\n"
            "  --screenshot  render in a hidden window for --wait seconds, save, exit\n"
            "  --script      timed mouse and keyboard input, for testing (see main.cpp)\n",
            prog);
}

#define COPY(field, value) snprintf((field), sizeof(field), "%s", (value))

/* The window's state; large, so not on the stack. */
static struct App app;

int main(int argc, char** argv) {
    static struct AutoRun autorun;
    const char* screenshot = NULL;
    double wait = 1.0;
    int win_w = 1000, win_h = 680;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--connect") && i + 3 < argc) {
            COPY(autorun.host, argv[++i]);
            autorun.port = atoi(argv[++i]);
            COPY(autorun.name, argv[++i]);
            autorun.connect = true;
        } else if (!strcmp(argv[i], "--password") && i + 1 < argc) {
            COPY(autorun.password, argv[++i]);
        } else if (!strcmp(argv[i], "--create")) {
            autorun.create = true;
        } else if (!strcmp(argv[i], "--say") && i + 1 < argc) {
            COPY(autorun.say, argv[++i]);
        } else if (!strcmp(argv[i], "--script") && i + 1 < argc) {
            if (script_load(argv[++i]) < 0) {
                fprintf(stderr, "cannot read script %s\n", argv[i]);
                return 2;
            }
        } else if (!strcmp(argv[i], "--settings")) {
            autorun.open_settings = true;
        } else if (!strcmp(argv[i], "--theme") && i + 1 < argc) {
            COPY(autorun.theme, argv[++i]);
        } else if (!strcmp(argv[i], "--wallpaper") && i + 1 < argc) {
            COPY(autorun.wallpaper, argv[++i]);
        } else if (!strcmp(argv[i], "--dm") && i + 1 < argc) {
            COPY(autorun.dm, argv[++i]); /* for screenshots */
        } else if (!strcmp(argv[i], "--emoji")) {
            autorun.open_emoji = true; /* for screenshots */
        } else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &win_w, &win_h) != 2 || win_w < 320 || win_h < 240) {
                usage(argv[0]);
                return 2;
            }
        } else if (!strcmp(argv[i], "--wait") && i + 1 < argc) {
            wait = atof(argv[++i]);
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    /* Times and dates follow the system locale, like the browser's; numbers
     * stay in the C locale (the settings file writes "0.25", not "0,25"). */
    setlocale(LC_TIME, "");

    if (sodium_init() < 0) {
        fprintf(stderr, "libsodium initialization failed\n");
        return 1;
    }
    glfwSetErrorCallback(glfw_error);
    if (!glfwInit()) return 1;

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif
    if (screenshot) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    GLFWwindow* window = glfwCreateWindow(win_w, win_h, "TCP Chat", NULL, NULL);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1); /* vsync */

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = NULL; /* no imgui.ini next to the binary */
    /* Screenshots compare pixel by pixel: a steady caret, not a blinking one. */
    if (screenshot) ImGui::GetIO().ConfigInputTextCursorBlink = false;
    ImGui::StyleColorsDark();
    ui_load_fonts();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    app_init(&app, &autorun);
    /* Time based: a hidden window may not be throttled by vsync. */
    const double started = glfwGetTime();
    const double screenshot_at = started + wait;
    char shown_title[64] = "TCP Chat";

    while (!glfwWindowShouldClose(window)) {
        /* Idle: sleep until input arrives, waking every 50 ms to check the
         * socket, instead of redrawing at full frame rate. Keeps CPU near 0. */
        if (screenshot) glfwPollEvents();
        else glfwWaitEventsTimeout(0.05);
        app_set_focused(&app, glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE);
        app_poll(&app);
        char title[64];
        app_window_title(&app, title, sizeof(title));
        if (strcmp(title, shown_title)) {
            glfwSetWindowTitle(window, title);
            COPY(shown_title, title);
        }
        if (app_take_attention_request(&app)) glfwRequestWindowAttention(window);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        script_run(glfwGetTime() - started);
        ImGui::NewFrame();
        app_draw(&app);
        ImGui::Render();

        int w, h;
        glfwGetFramebufferSize(window, &w, &h);
        glViewport(0, 0, w, h);
        struct Color bg = app_clear_color(&app);
        glClearColor(bg.r, bg.g, bg.b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        if (screenshot && glfwGetTime() >= screenshot_at) {
            int rc = save_ppm(screenshot, w, h) ? 0 : 1;
            glfwSetWindowShouldClose(window, GLFW_TRUE);
            if (rc) fprintf(stderr, "cannot write %s\n", screenshot);
        }
        glfwSwapBuffers(window);
    }

    app_free(&app); /* while the GL context still exists: it frees textures */
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
