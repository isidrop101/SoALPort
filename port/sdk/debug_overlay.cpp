/* Debug overlay (PC only): a small ImGui box in the top-right
 * corner so a screenshot carries its own timing.
 *   time  = seconds since launch (the 60 Hz retrace clock's origin)
 *   frame = game frames = VIWaitForRetrace calls: the SAME counter SOA_PAD_SCRIPT
 *           uses, so "frame 1520" in a screenshot can be replayed as SOA_PAD_SCRIPT="1520:..."
 *   retrace = the 60 Hz clock the game paces on (frame < retrace when the game runs slow)
 *   fps = pictures presented over the last second (with frame interpolation more than the game's own frames, which
 *   are then shown as "game N"), and the local wall clock.
 *   state = the game-state detector's line (sdk/gamestate.c): "state BATTLE_COMMAND (btl m5 p1) a103a"
 * F3 toggles it; SOA_OVERLAY=0 starts it hidden.  Drawn by vi_frame.c just before
 * aurora_end_frame, i.e. inside the frame Aurora's ImGui pass renders on top of the game. */
#include <aurora/imgui.h>

#include <SDL3/SDL.h>
#include <cstdlib>
#include <ctime>

extern "C" {

static bool s_on = true;
static bool s_init;
static unsigned s_fps_frames, s_fps_game0;
static double s_fps, s_fps_game, s_fps_t0;

double soa_vi_speed_now(int* level, int* held);
int soa_state_overlay_text(char* buf, int n);
unsigned soa_pad_frame(void); /* pad_input.c */

void soa_overlay_key(int sdl_scancode) {
    if (sdl_scancode == SDL_SCANCODE_F3) s_on = !s_on;
}

void soa_overlay_draw(unsigned retrace, double secs) {
    if (!s_init) {
        const char* e = getenv("SOA_OVERLAY");
        s_on = !(e && e[0] == '0');
        s_init = true;
    }
    ++s_fps_frames; /* drawn once per presented picture (vi_frame.c draw_overlays) */
    if (secs - s_fps_t0 >= 1.0) {
        s_fps = s_fps_frames / (secs - s_fps_t0);
        s_fps_game = (soa_pad_frame() - s_fps_game0) / (secs - s_fps_t0);
        s_fps_frames = 0;
        s_fps_game0 = soa_pad_frame();
        s_fps_t0 = secs;
    }
    if (!s_on) return;

    char wall[16];
    time_t now = time(nullptr);
    strftime(wall, sizeof wall, "%H:%M:%S", localtime(&now));

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 8.0f, vp->WorkPos.y + 8.0f),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("soa_overlay", nullptr, fl)) {
        int m = (int)(secs / 60.0);
        ImGui::Text("t %02d:%06.3f   %s", m, secs - m * 60.0, wall);
        ImGui::Text("frame %u   retrace %u", soa_pad_frame(), retrace);
        int held = 0;
        double sp = soa_vi_speed_now(nullptr, &held);
        if (s_fps > s_fps_game * 1.3) ImGui::Text("%.1f fps (game %.1f)   x%g%s (Space)   (F3 hides)", s_fps, s_fps_game, sp, held ? " held" : "");
        else ImGui::Text("%.1f fps   x%g%s (Space)   (F3 hides)", s_fps, sp, held ? " held" : "");
        char st[128];
        soa_state_overlay_text(st, sizeof st); /* port/sdk/gamestate.c */
        ImGui::Text("%s", st);
    }
    ImGui::End();
}

}

/* the pause (P, vi_frame.c): a label in the middle of the frozen picture */
extern "C" void soa_pause_draw(void) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("soa_pause", nullptr, fl)) {
        ImGui::SetWindowFontScale(2.0f);
        ImGui::TextUnformatted("PAUSED");
        ImGui::SetWindowFontScale(1.0f);
        ImGui::TextUnformatted("P to resume");
    }
    ImGui::End();
}
