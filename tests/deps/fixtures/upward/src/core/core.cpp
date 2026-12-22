// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#include "sysdeps.h"
#include <SDL3/SDL.h>				// host-api
#include "hooks.h"
#include "../service/service.h"		// upward
#include "tables.cpp"				// include-cpp
#ifdef HOST_ONE
#include "show_one.h"				// upward, inside an #if
#endif

extern int service_calls;			// extern: the service's global
extern void ServicePoke(void);		// local-decl: the service's function

static ThingHook the_hook;

void RegisterThingHook(ThingHook hook)
{
	the_hook = hook;
	ServiceInit();
	if (service_calls > 3)
		ServicePoke();
}
