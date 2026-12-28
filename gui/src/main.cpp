#include "control_client.hpp"
#include "shm_reader.hpp"

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"

#include <SDL.h>
#include <SDL_opengl.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace {

const char* cmd_status_text(bool ok, const std::string& last_msg, const std::string& last_err) {
    if (!last_err.empty()) return last_err.c_str();
    if (!last_msg.empty()) return last_msg.c_str();
    return ok ? "Ready" : "Disconnected";
}

} // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    SDL_Window* window = SDL_CreateWindow(
        "WIMP Preview & Control",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1280, 760,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_GLContext gl_ctx = SDL_GL_CreateContext(window);
    SDL_GL_MakeCurrent(window, gl_ctx);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();

    ImGui_ImplSDL2_InitForOpenGL(window, gl_ctx);
    ImGui_ImplOpenGL3_Init("#version 130");

    wimp_gui::ShmPreviewReader shm;
    wimp_gui::ControlClient ctrl;

    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    uint32_t tex_w = 0, tex_h = 0;
    std::vector<uint8_t> frame_buf;

    wimp_gui::DaemonStatus status{};
    uint64_t prev_frames = 0;
    auto prev_status_tp = std::chrono::steady_clock::now();
    float stream_fps = 0.0f;
    std::string last_cmd_msg;
    std::string last_err;

    bool running = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) running = false;
            if (event.type == SDL_WINDOWEVENT &&
                event.window.event == SDL_WINDOWEVENT_CLOSE &&
                event.window.windowID == SDL_GetWindowID(window)) {
                running = false;
                }
        }

        if (!shm.is_open()) {
            shm.open("/wimp_preview");
        }

        if (shm.try_read_frame(frame_buf)) {
            const uint32_t w = shm.width();
            const uint32_t h = shm.height();
            glBindTexture(GL_TEXTURE_2D, tex_id);
            if (w != tex_w || h != tex_h) {
                tex_w = w;
                tex_h = h;
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                             static_cast<GLsizei>(tex_w), static_cast<GLsizei>(tex_h),
                             0, GL_BGRA, GL_UNSIGNED_BYTE, frame_buf.data());
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                                static_cast<GLsizei>(tex_w), static_cast<GLsizei>(tex_h),
                                GL_BGRA, GL_UNSIGNED_BYTE, frame_buf.data());
            }
        }

        const auto now = std::chrono::steady_clock::now();
        const double elapsed_s = std::chrono::duration<double>(now - prev_status_tp).count();
        if (elapsed_s >= 0.25) {
            wimp_gui::DaemonStatus next{};
            std::string err;
            if (ctrl.get_status(next, &err)) {
                if (prev_frames > 0 && next.frames >= prev_frames) {
                    stream_fps = static_cast<float>((next.frames - prev_frames) / elapsed_s);
                }
                prev_frames = next.frames;
                status = next;
                last_err.clear();
            } else {
                status.ok = false;
                last_err = err;
            }
            prev_status_tp = now;
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGui::Begin("Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Socket: %s", ctrl.socket_path().c_str());
        ImGui::Text("Daemon: %s | Backend: %s",
                    status.ok ? "connected" : "offline",
                    status.ok ? status.backend.c_str() : "-");
        ImGui::Text("Stream: %s | Sink FPS: %.1f | GUI FPS: %.1f",
                    shm.is_live() ? "LIVE" : "OFFLINE",
                    stream_fps, io.Framerate);
        ImGui::Text("Frames: %llu | SHM seq: %llu",
                    static_cast<unsigned long long>(status.frames),
                    static_cast<unsigned long long>(shm.last_seq()));

        ImGui::Separator();
        ImGui::Text("Rotation");
        int rot = status.rotation;
        auto set_rot = [&](int deg) {
            std::string reply, err;
            std::string cmd = "SET_ROTATION " + std::to_string(deg);
            if (ctrl.send_command(cmd, reply, &err)) {
                status.rotation = deg;
                last_cmd_msg = reply;
                last_err.clear();
            } else {
                last_err = err;
            }
        };
        if (ImGui::RadioButton("0", rot == 0)) { set_rot(0); }
        ImGui::SameLine();
        if (ImGui::RadioButton("90", rot == 90)) { set_rot(90); }
        ImGui::SameLine();
        if (ImGui::RadioButton("180", rot == 180)) { set_rot(180); }
        ImGui::SameLine();
        if (ImGui::RadioButton("270", rot == 270)) { set_rot(270); }

        bool mirror = status.mirror;
        if (ImGui::Checkbox("Mirror Horizontal", &mirror)) {
            std::string reply, err;
            if (ctrl.send_command(mirror ? "SET_MIRROR 1" : "SET_MIRROR 0", reply, &err)) {
                status.mirror = mirror;
                last_cmd_msg = reply;
                last_err.clear();
            } else {
                last_err = err;
            }
        }

        bool letterbox = status.letterbox;
        if (ImGui::Checkbox("Letterbox", &letterbox)) {
            std::string reply, err;
            if (ctrl.send_command(letterbox ? "SET_LETTERBOX 1" : "SET_LETTERBOX 0", reply, &err)) {
                status.letterbox = letterbox;
                last_cmd_msg = reply;
                last_err.clear();
            } else {
                last_err = err;
            }
        }

        ImGui::Separator();
        if (ImGui::Button("Reconnect")) {
            shm.close();
            std::string reply, err;
            // Add RECONNECT / FLUSH handling in ControlServer if you want a forced ADB rearm.
            if (ctrl.send_command("PING", reply, &err)) {
                last_cmd_msg = "Re-checked SHM & daemon (" + reply + ")";
                last_err.clear();
            } else {
                last_err = err;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh Status")) {
            std::string err;
            if (ctrl.get_status(status, &err)) {
                last_cmd_msg = status.raw;
                last_err.clear();
            } else {
                last_err = err;
            }
        }
        ImGui::TextWrapped("Last: %s", cmd_status_text(status.ok, last_cmd_msg, last_err));
        ImGui::End();

        ImGui::Begin("Preview");
        if (tex_w > 0 && tex_h > 0) {
            ImVec2 avail = ImGui::GetContentRegionAvail();
            float aspect = static_cast<float>(tex_w) / static_cast<float>(tex_h);
            ImVec2 size = avail;
            if (size.x / aspect > size.y) size.x = size.y * aspect;
            else size.y = size.x / aspect;
            ImGui::Image(static_cast<ImTextureID>(static_cast<uintptr_t>(tex_id)), size);
        } else {
            ImGui::Text("Waiting for /dev/shm/wimp_preview...");
        }
        ImGui::End();

        ImGui::Render();
        glViewport(0, 0, static_cast<int>(io.DisplaySize.x), static_cast<int>(io.DisplaySize.y));
        glClearColor(0.08f, 0.08f, 0.10f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
    }

    glDeleteTextures(1, &tex_id);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    SDL_GL_DeleteContext(gl_ctx);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
