// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <string>

#include <SDL3/SDL_events.h>
#include <fmt/format.h>
#include <imgui.h>

#include "imgui/imgui_layer.h"
#include "port/preparation.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace Port {

namespace {

class ProgressLayer final : public ImGui::Layer {
public:
    ProgressLayer() {
        AddLayer(this);
    }
    ~ProgressLayer() override {
        RemoveLayer(this);
    }

    void Draw() override {
        const auto* viewport = ImGui::GetMainViewport();
        auto* list = ImGui::GetForegroundDrawList();
        const float unit = viewport->Size.y / 1080.0f;
        const ImVec2 center{viewport->Pos.x + viewport->Size.x / 2,
                            viewport->Pos.y + viewport->Size.y / 2};
        list->AddRectFilled(viewport->Pos,
                            {viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y},
                            IM_COL32_BLACK);

        const auto text = [&](const std::string& line, float y, float size, ImU32 color) {
            size = std::max(size * unit, 13.0f);
            const float width =
                ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, line.c_str()).x;
            list->AddText(ImGui::GetFont(), size, {center.x - width / 2, center.y + y * unit}, color,
                          line.c_str());
        };
        const float half_width = 320.0f * unit;
        const float height = std::max(4.0f * unit, 2.0f);
        text("Preparing graphics", -90.0f, 40.0f, IM_COL32_WHITE);
        list->AddRectFilled({center.x - half_width, center.y},
                            {center.x + half_width, center.y + height}, IM_COL32(50, 56, 72, 255));
        list->AddRectFilled({center.x - half_width, center.y},
                            {center.x - half_width + 2 * half_width * part, center.y + height},
                            IM_COL32(110, 170, 240, 255));
        text(fmt::format("{:.0f} %", part * 100.0f), 24.0f, 26.0f, IM_COL32(200, 206, 220, 255));
        text("The first start takes longer, so that the game runs smoothly from then on.", 72.0f,
             22.0f, IM_COL32(150, 156, 170, 255));
    }

    float part{};
};

} // namespace

void PreparePipelines(Vulkan::Presenter& presenter) {
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::milliseconds pause_between_frames{50};
    ProgressLayer layer;
    auto last_frame = Clock::now();

    presenter.GetRasterizer().GetPipelineCache().WarmUp([&](u32 done, u32 total) {
        const auto now = Clock::now();
        if (now - last_frame >= pause_between_frames) {
            last_frame = now;
            layer.part = total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
            SDL_PumpEvents(); // They are handled once the game runs.
            presenter.Present(presenter.PrepareBlankFrame(false));
        }
        return !SDL_HasEvent(SDL_EVENT_QUIT) && !SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED);
    });
}

} // namespace Port
