/*
 *  native_services.cpp - the native-op entries of the guest-facing services
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  RAVE, OpenGL and the game controller driver each take one native op.
 *  The CPU glue calls whatever is registered for the op (thunks.h) and
 *  includes none of their headers; here each service's routine is made
 *  from the registers and registered. A service can register its own
 *  routine from its Init instead, and its lines here then go.
 */

#include "sysdeps.h"
#include "thunks.h"
#include "rave.h"
#include "opengl.h"
#include "gamepad.h"

// The arguments are copied out first: a service may run guest code, which
// changes the registers, before it has read them all

static void rave_native_op(uint32 *gpr, double *fpr)
{
	// r12 says which method (set by the entry stub), r2 which copy of the plug-in
	uint32 args[8];
	for (int i = 0; i < 8; i++)
		args[i] = gpr[3 + i];
	double f1 = fpr[1];
	gpr[3] = RaveDispatch(gpr[12], gpr[2], args, &f1);
	fpr[1] = f1;
}

static void opengl_native_op(uint32 *gpr, double *fpr)
{
	// r12 says which call (set by the library's stub), r2 which application's copy of the library
	GLCall call;
	for (int i = 0; i < 8; i++)
		call.gpr[i] = gpr[3 + i];
	for (int i = 0; i < 13; i++)
		call.fpr[i] = fpr[1 + i];
	call.sp = gpr[1];
	call.toc = gpr[2];
	gpr[3] = GLDispatch(gpr[12], call);
}

static void gamepad_native_op(uint32 *gpr, double *)
{
	// r12 says which entry (set by the driver's stub), r2 which copy of the driver
	uint32 args[8];
	for (int i = 0; i < 8; i++)
		args[i] = gpr[3 + i];
	gpr[3] = GamepadDispatch(gpr[12], gpr[2], args, gpr[1]);
}

void NativeServicesRegister(void)
{
	NativeServiceRegister(NATIVE_RAVE, rave_native_op);
	NativeServiceRegister(NATIVE_OPENGL, opengl_native_op);
	NativeServiceRegister(NATIVE_GAMEPAD, gamepad_native_op);
}
