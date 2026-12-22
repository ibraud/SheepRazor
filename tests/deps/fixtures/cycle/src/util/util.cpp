// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#include "sysdeps.h"
#include "util.h"
#include "../core/core.h"

int UtilClamp(int value)
{
	return value < 0 ? 0 : value;
}
