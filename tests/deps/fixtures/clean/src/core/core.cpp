// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#include "sysdeps.h"
#include <stdio.h>
#include "hooks.h"
#include "vendored.h"		// not in the tree: the layer map skips it
// #include "service.h"		in a comment: not an include
/* #include "service/service.h" */
#if 0
#include "../service/service.h"
#endif

static ThingHook the_hook;
static const char *text = "#include \"../service/service.h\"";

void RegisterThingHook(ThingHook hook)
{
	the_hook = hook;
}
