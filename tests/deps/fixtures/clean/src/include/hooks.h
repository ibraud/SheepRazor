// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The interface the core owns: a service registers its hook here.
#ifndef HOOKS_H
#define HOOKS_H
#include "thing_defs.h"
typedef void (*ThingHook)(const Thing *);
void RegisterThingHook(ThingHook hook);
void HostShow(const Thing *thing);
#endif
