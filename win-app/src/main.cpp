#include <winsock2.h>
#include <windows.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include "resource.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include "audio_engine.h"
#include "dsp_worker.h"
#include "reporter.h"
#include "settings.h"
#include "version.h"
#include "ui.h"

#include <cstdio>

int WINAPI WinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    AppSettings settings;
    load_settings(settings);

    if (!glfwInit()) {
        WSACleanup();
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

    GLFWwindow* window = glfwCreateWindow(settings.window_width, settings.window_height, "Mondrian " MONDRIAN_APP_VERSION, nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        WSACleanup();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // Show the embedded app icon in the title bar, taskbar, and Alt-Tab switcher.
    {
        HWND hwnd = glfwGetWin32Window(window);
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        if (hwnd) {
            HICON icon_big = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
            HICON icon_small = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
            if (icon_big) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon_big);
            if (icon_small) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon_small);
        }
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Do not write imgui.ini or touch registry
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 3.0f;
    style.FrameRounding = 3.0f;

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    {
        AudioEngine audio;
        DspWorker dsp(audio);
        dsp.start();

        Reporter reporter;
        reporter.start();

        MondrianUI ui(settings, audio, dsp, reporter);
        ui.init_gl();

        while (!glfwWindowShouldClose(window)) {
            glfwPollEvents();

            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            ImGui::NewFrame();

            ui.render();

            ImGui::Render();
            int display_w = 0, display_h = 0;
            glfwGetFramebufferSize(window, &display_w, &display_h);
            glViewport(0, 0, display_w, display_h);
            glClearColor(0.08f, 0.09f, 0.11f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

            glfwSwapBuffers(window);
        }

        // Save final window size
        int win_w = 0, win_h = 0;
        glfwGetWindowSize(window, &win_w, &win_h);
        if (win_w >= 640 && win_h >= 480) {
            settings.window_width = win_w;
            settings.window_height = win_h;
        }
        save_settings(settings);

        // Guaranteed unkey and clean shutdown
        reporter.stop();
        dsp.set_ptt_requested(false);
        audio.stop();
        dsp.notify_audio_stopped();
        dsp.stop();
        ui.shutdown_gl();
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    glfwDestroyWindow(window);
    glfwTerminate();
    WSACleanup();
    return 0;
}
