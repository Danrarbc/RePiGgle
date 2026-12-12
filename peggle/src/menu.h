// F1 menu, performance overlay and cheats badge (menu.cpp).

#pragma once

namespace rex::ui {
class ImGuiDrawer;
class Window;
}  // namespace rex::ui

namespace peggle {

void CreateMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window);

}  // namespace peggle
