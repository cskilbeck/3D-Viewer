#include "native_menu.h"
#include "imgui.h"

namespace ui_menu
{
    namespace
    {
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
                    if(it.has_color) {
                        ImVec2 pos = ImGui::GetCursorScreenPos();
                        if(ImGui::MenuItem(it.label.c_str(), it.shortcut.empty() ? nullptr : it.shortcut.c_str(), false, it.enabled)) {
                            if(it.id > 0 && on_command) {
                                on_command(it.id);
                            }
                        }
                        if(!it.tooltip.empty()) {
                            ImGui::SetItemTooltip("%s", it.tooltip.c_str());
                        }
                        float box_size = ImGui::GetFontSize();
                        float pos_x = pos.x + ImGui::GetItemRectSize().x - box_size - ImGui::GetStyle().ItemSpacing.x;
                        ImVec2 saved_pos = ImGui::GetCursorScreenPos();
                        ImGui::SetCursorScreenPos(ImVec2(pos_x, pos.y));
                        ImGui::ColorButton("##color_swatch",
                                           { it.color[0], it.color[1], it.color[2], 1.0f },
                                           ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                                           ImVec2(box_size, box_size));
                        ImGui::SetCursorScreenPos(saved_pos);
                    } else {
                        if(ImGui::MenuItem(it.label.c_str(), it.shortcut.empty() ? nullptr : it.shortcut.c_str(), false, it.enabled)) {
                            if(it.id > 0 && on_command) {
                                on_command(it.id);
                            }
                        }
                        if(!it.tooltip.empty()) {
                            ImGui::SetItemTooltip("%s", it.tooltip.c_str());
                        }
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
