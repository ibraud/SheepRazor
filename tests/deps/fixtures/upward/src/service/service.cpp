// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#include "sysdeps.h"
#include "hooks.h"
#include "service.h"

int service_calls = 0;

static void on_thing(const Thing *thing)
{
	service_calls++;
	HostShow(thing);
}

void ServiceInit(void)
{
	RegisterThingHook(on_thing);
}

void ServicePoke(void)
{
	service_calls = 0;
}
