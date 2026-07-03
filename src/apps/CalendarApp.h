#pragma once

#include "MiniApp.h"

namespace papyrix {
namespace calendar_app {

void enter(Core& core);
bool update(Core& core);
void onButton(Core& core, Button btn);
bool render(Core& core);
void exit(Core& core);
void renderMenu(Core& core);
void onMenuButton(Core& core, Button btn);

}  // namespace calendar_app
}  // namespace papyrix
