#pragma once
#include "Host.h"

bool dispatchGraphics(const char* name, PPUContext& ctx, u8* memory);
void checkGraphics(bool window);
void enableGraphicsWindow();
