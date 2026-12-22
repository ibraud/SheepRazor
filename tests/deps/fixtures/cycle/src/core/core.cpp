// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#include "sysdeps.h"
#include "core.h"
#include "../util/util.h"

int CoreStep(State *state)
{
	return UtilClamp(state->step);
}
