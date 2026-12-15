#include "native_menu.h"

#if !defined(_WIN32) && !defined(__APPLE__)

namespace ui_menu
{
    struct native_menu::impl
    {
    };

    native_menu::native_menu() : pimpl(std::make_unique<impl>())
    {
    }

    native_menu::~native_menu() = default;

    bool native_menu::init(SDL_Window *, menu_bar_spec const &)
    {
        // Linux uses the ImGui menu bar.
        return false;
    }

    void native_menu::shutdown()
    {
    }

    bool native_menu::is_native() const
    {
        return false;
    }

    void native_menu::sync(menu_bar_spec const &)
    {
    }

    bool native_menu::poll_command(int &)
    {
        return false;
    }

}    // namespace ui_menu

#endif
