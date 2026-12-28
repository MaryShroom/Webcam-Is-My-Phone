#include "control_client.hpp"
#include "shm_reader.hpp"

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"

#include <SDL.h>
#include <SDL_opengl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include <array>
#include <sstream>

namespace {

const char* cmd_status_text(bool ok, const std::string& last_msg, const std::string& last_err) {
    if (!last_err.empty()) return last_err.c_str();
    if (!last_msg.empty()) return last_msg.c_str();
    return ok ? "Ready" : "Disconnected";
}

struct AdbDevice {
    std::string serial;
    std::string state; // "device", "unauthorized", "offline"
};

std::vector<AdbDevice> fetch_adb_devices() {
    std::vector<AdbDevice> out;
    FILE* pipe = ::popen("adb devices 2>/dev/null", "r");
    if (!pipe) return out;

    std::array<char, 256> buf{};
    std::string output;
    while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe)) {
        output += buf.data();
    }
    ::pclose(pipe);

    std::istringstream iss(output);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty() || line.rfind("List of devices", 0) == 0) continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        std::string serial = line.substr(0, tab);
        std::string state = line.substr(tab + 1);
        while (!state.empty() && (state.back() == '\r' || state.back() == '\n' || state.back() == ' ')) {
            state.pop_back();
        }
        if (!serial.empty()) {
            out.push_back(AdbDevice{std::move(serial), std::move(state)});
        }
    }
    return out;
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

    constexpr int kInitialWidth = 640;
    constexpr int kInitialHeight = 640;

    SDL_Window* window = SDL_CreateWindow(
        "WIMP Preview & Control",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        kInitialWidth, kInitialHeight,
        SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI);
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

    std::vector<AdbDevice> adb_devices;
    int selected_adb_idx = -1;
    std::string active_serial;

    uint64_t frame_idx = 0;
    int last_fitted_w = 0;
    int last_fitted_h = 0;
    bool has_fitted_after_first = false;

    const ImGuiWindowFlags panel_flags =
    ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoTitleBar |
    ImGuiWindowFlags_NoBringToFrontOnFocus;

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

        int win_w = 0, win_h = 0;
        SDL_GetWindowSize(window, &win_w, &win_h);
        const float fwin_w = static_cast<float>(std::max(win_w, 320));

        // Compute preview dimensions (capped so controls always fit comfortably).
        float preview_img_w = fwin_w - 32.0f;
        float preview_img_h = 360.0f;
        if (tex_w > 0 && tex_h > 0) {
            const float aspect = static_cast<float>(tex_w) / static_cast<float>(tex_h);
            const float max_preview_w = 640.0f;
            const float max_preview_h = 360.0f;
            preview_img_w = std::min(static_cast<float>(tex_w), max_preview_w);
            preview_img_h = preview_img_w / aspect;
            if (preview_img_h > max_preview_h) {
                preview_img_h = max_preview_h;
                preview_img_w = preview_img_h * aspect;
            }
        }

        const float preview_win_w = has_fitted_after_first
        ? std::max(fwin_w, preview_img_w + 24.0f)
        : fwin_w;
        const float preview_win_h = preview_img_h + 24.0f;

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        // Top row: Preview
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(preview_win_w, preview_win_h), ImGuiCond_Always);
        ImGui::Begin("Preview", nullptr, panel_flags);
        if (tex_w > 0 && tex_h > 0) {
            const float avail_x = ImGui::GetContentRegionAvail().x;
            const float aspect = static_cast<float>(tex_w) / static_cast<float>(tex_h);
            const float draw_w = std::min(avail_x, preview_img_w);
            const float draw_h = draw_w / aspect;
            const float pad_x = std::max(0.0f, (avail_x - draw_w) * 0.5f);
            if (pad_x > 0.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
            ImGui::Image(static_cast<ImTextureID>(static_cast<uintptr_t>(tex_id)), ImVec2(draw_w, draw_h));
        } else {
            ImGui::Dummy(ImVec2(0.0f, 120.0f));
            ImGui::Text("Waiting for /dev/shm/wimp_preview...");
        }
        const float actual_preview_h = ImGui::GetWindowSize().y;
        ImGui::End();

        // Bottom row: Controls
        ImGui::SetNextWindowPos(ImVec2(0.0f, actual_preview_h), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(preview_win_w, 0.0f), ImGuiCond_Always);
        ImGui::Begin("Controls", nullptr, panel_flags | ImGuiWindowFlags_AlwaysAutoResize);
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

        // ADB Devices
        ImGui::Separator();
        ImGui::Text("ADB Device: %s", active_serial.empty() ? "(auto/default)" : active_serial.c_str());

        if (ImGui::Button("Refresh ADB")) {
            adb_devices = fetch_adb_devices();
            selected_adb_idx = -1;
            for (int i = 0; i < static_cast<int>(adb_devices.size()); ++i) {
                if (!active_serial.empty() && adb_devices[i].serial == active_serial) {
                    selected_adb_idx = i;
                    break;
                }
                if (selected_adb_idx < 0 && adb_devices[i].state == "device") {
                    selected_adb_idx = i;
                }
            }
            last_cmd_msg = "Found " + std::to_string(adb_devices.size()) + " ADB entry(s)";
            last_err.clear();
        }

        std::vector<std::string> combo_labels;
        std::vector<const char*> combo_ptrs;
        combo_labels.reserve(adb_devices.size());
        combo_ptrs.reserve(adb_devices.size());
        for (const auto& d : adb_devices) {
            combo_labels.push_back(d.serial + " (" + d.state + ")");
            combo_ptrs.push_back(combo_labels.back().c_str());
        }

        if (combo_ptrs.empty()) {
            ImGui::BeginDisabled();
            int dummy = 0;
            const char* empty_items[] = {"<no devices>"};
            ImGui::Combo("Serial", &dummy, empty_items, 1);
            ImGui::EndDisabled();
        } else {
            if (selected_adb_idx < 0 || selected_adb_idx >= static_cast<int>(combo_ptrs.size())) {
                selected_adb_idx = 0;
            }
            ImGui::Combo("Serial", &selected_adb_idx, combo_ptrs.data(), static_cast<int>(combo_ptrs.size()));
        }

        ImGui::SameLine();
        const bool can_apply = !adb_devices.empty() && selected_adb_idx >= 0 &&
        selected_adb_idx < static_cast<int>(adb_devices.size());
        if (!can_apply) ImGui::BeginDisabled();
        if (ImGui::Button("Apply Serial")) {
            const std::string& chosen = adb_devices[selected_adb_idx].serial;
            std::string reply, err;
            if (ctrl.send_command("SET_SERIAL " + chosen, reply, &err)) {
                active_serial = chosen;
                std::string rearm_reply, rearm_err;
                if (ctrl.send_command("REARM_ADB", rearm_reply, &rearm_err)) {
                    last_cmd_msg = reply + " | " + rearm_reply;
                } else {
                    last_cmd_msg = reply + " (rearm: " + rearm_err + ")";
                }
                last_err.clear();
            } else {
                last_err = err;
            }
        }
        if (!can_apply) ImGui::EndDisabled();

        // Camera
        ImGui::Separator();
        ImGui::Text("Camera (%s, back %d/%d)",
                    status.cam_facing.c_str(),
                    status.back_cams > 0 ? status.back_idx + 1 : 0,
                    status.back_cams);
        if (ImGui::Button("Front / Back")) {
            std::string reply, err;
            if (ctrl.send_command("TOGGLE_CAMERA", reply, &err)) {
                status.cam_facing = (status.cam_facing == "front") ? "back" : "front";
                last_cmd_msg = reply;
                last_err.clear();
            } else {
                last_err = err;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Next Back Cam")) {
            std::string reply, err;
            if (ctrl.send_command("CYCLE_BACK_CAMERA", reply, &err)) {
                status.cam_facing = "back";
                if (status.back_cams > 0) {
                    status.back_idx = (status.back_idx + 1) % status.back_cams;
                }
                last_cmd_msg = reply;
                last_err.clear();
            } else {
                last_err = err;
            }
        }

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

        const float actual_controls_h = ImGui::GetWindowSize().y;
        const float actual_controls_w = ImGui::GetWindowSize().x;
        ImGui::End();

        // After the 1st frame finishes, fit the SDL window to the stacked Preview + Controls size.
        if (frame_idx >= 1) {
            const int target_w = static_cast<int>(std::ceil(std::max(preview_win_w, actual_controls_w)));
            const int target_h = static_cast<int>(std::ceil(actual_preview_h + actual_controls_h));
            if (!has_fitted_after_first || target_w != last_fitted_w || target_h != last_fitted_h) {
                SDL_SetWindowSize(window, target_w, target_h);
                last_fitted_w = target_w;
                last_fitted_h = target_h;
                has_fitted_after_first = true;
            }
        }

        ImGui::Render();
        glViewport(0, 0, static_cast<int>(io.DisplaySize.x), static_cast<int>(io.DisplaySize.y));
        glClearColor(0.08f, 0.08f, 0.10f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
        ++frame_idx;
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
