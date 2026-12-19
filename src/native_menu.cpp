#include "native_menu.h"
#include "imgui.h"

namespace ui_menu
{
    namespace
    {
        // Paint a color swatch at the right hand end of the last item. It's only decoration so it
        // goes straight into the draw list, the menu item handles the input and the layout

        void draw_item_swatch(std::array<float, 3> const &color)
        {
            ImGuiStyle const &style = ImGui::GetStyle();
            ImVec2 const item_min = ImGui::GetItemRectMin();
            ImVec2 const item_max = ImGui::GetItemRectMax();
            float const size = ImGui::GetFontSize();
            ImVec2 const min(item_max.x - style.ItemSpacing.x * 0.5f - size, (item_min.y + item_max.y - size) * 0.5f);
            ImVec2 const max(min.x + size, min.y + size);
            ImDrawList *draw_list = ImGui::GetWindowDrawList();
            draw_list->AddRectFilled(min, max, ImGui::GetColorU32(ImVec4(color[0], color[1], color[2], 1.0f)), style.FrameRounding);
            draw_list->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), style.FrameRounding);
        }

        //////////////////////////////////////////////////////////////////////

        void render_imgui_items(std::vector<item> const &items, std::function<void(int)> const &on_command)
        {
            for(size_t i = 0; i < items.size(); ++i) {
                item const &it = items[i];
                ImGui::PushID(static_cast<int>(i));

                switch(it.kind) {
                case item_kind::separator:
                    ImGui::Separator();
                    break;

                case item_kind::submenu:
                    if(ImGui::BeginMenu(it.label.c_str(), it.enabled)) {
                        render_imgui_items(it.children, on_command);
                        ImGui::EndMenu();
                    }
                    break;

                case item_kind::action:
                    if(ImGui::MenuItem(it.label.c_str(), it.shortcut.empty() ? nullptr : it.shortcut.c_str(), false, it.enabled)) {
                        if(it.id > 0 && on_command) {
                            on_command(it.id);
                        }
                    }
                    if(!it.tooltip.empty()) {
                        ImGui::SetItemTooltip("%s", it.tooltip.c_str());
                    }
                    if(it.has_color) {
                        draw_item_swatch(it.color);
                    }
                    break;

                case item_kind::checkbox:
                case item_kind::radio:
                    if(ImGui::MenuItem(it.label.c_str(), it.shortcut.empty() ? nullptr : it.shortcut.c_str(), it.checked, it.enabled)) {
                        if(it.id > 0 && on_command) {
                            on_command(it.id);
                        }
                    }
                    if(!it.tooltip.empty()) {
                        ImGui::SetItemTooltip("%s", it.tooltip.c_str());
                    }
                    break;
                }

                ImGui::PopID();
            }
        }
    }    // namespace

    //////////////////////////////////////////////////////////////////////

    void render_imgui_menu_bar(menu_bar_spec const &spec, std::function<void(int)> const &on_command, std::string const &right_text)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        if(ImGui::BeginMainMenuBar()) {
            for(auto const &menu : spec.menus) {
                if(menu.kind != item_kind::submenu) {
                    continue;
                }
                if(ImGui::BeginMenu(menu.label.c_str(), menu.enabled)) {
                    render_imgui_items(menu.children, on_command);
                    ImGui::EndMenu();
                }
            }
            if(!right_text.empty()) {
                float text_width = ImGui::CalcTextSize(right_text.c_str()).x;
                float pos_x = ImGui::GetWindowWidth() - text_width - ImGui::GetStyle().ItemSpacing.x;
                if(pos_x > ImGui::GetCursorPosX()) {
                    ImGui::SetCursorPosX(pos_x);
                    ImGui::TextUnformatted(right_text.c_str());
                }
            }
            ImGui::EndMainMenuBar();
        }
        ImGui::PopStyleVar(1);
    }

}    // namespace ui_menu
