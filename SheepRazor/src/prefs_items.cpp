/*
 *  prefs_items.cpp - Common preferences items
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"

#include "sys.h"
#include "prefs.h"


// Common preferences items (those which exist on all platforms)
prefs_desc common_prefs_items[] = {
	{"disk", TYPE_STRING, true,         "device/file name of Mac volume"},
	{"floppy", TYPE_STRING, true,       "device/file name of Mac floppy drive"},
	{"cdrom", TYPE_STRING, true,        "device/file names of Mac CD-ROM drive"},
	{"extfs", TYPE_STRING, false,       "root path of ExtFS"},
	{"displays", TYPE_INT32, false,     "number of guest displays in seamless mode (1 to 4); not given, one per host display at startup (macOS)"},
	{"extfsname", TYPE_STRING, false,   "name of the ExtFS volume on the Mac desktop"},
	{"scsi0", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 0"},
	{"scsi1", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 1"},
	{"scsi2", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 2"},
	{"scsi3", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 3"},
	{"scsi4", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 4"},
	{"scsi5", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 5"},
	{"scsi6", TYPE_STRING, false,       "SCSI target for Mac SCSI ID 6"},
	{"screen", TYPE_STRING, false,      "video mode"},
	{"windowmodes", TYPE_INT32, false,  "bitmap of allowed window video modes"},
	{"screenmodes", TYPE_INT32, false,  "bitmap of allowed fullscreen video modes"},
	{"seriala", TYPE_STRING, false,     "device name of Mac serial port A"},
	{"serialb", TYPE_STRING, false,     "device name of Mac serial port B"},
	{"rom", TYPE_STRING, false,         "path of ROM file"},
	{"bootdrive", TYPE_INT32, false,    "boot drive number"},
	{"bootdriver", TYPE_INT32, false,   "boot driver number"},
	{"ramsize", TYPE_INT32, false,      "size of Mac RAM in bytes"},
	{"frameskip", TYPE_INT32, false,    "number of frames to skip in refreshed video modes"},
	{"testctl", TYPE_INT32, false,      "loopback TCP port for scripted test control (0 = off)"},
	{"gfxaccel", TYPE_BOOLEAN, false,   "turn on QuickDraw acceleration"},
	{"rave", TYPE_BOOLEAN, false,       "offer the guest a RAVE 3D drawing engine (needs the plug-in in its Extensions folder)"},
	{"ravegpu", TYPE_BOOLEAN, false,    "draw for the RAVE engine on the host's GPU where possible"},
	{"opengl", TYPE_BOOLEAN, false,     "offer the guest OpenGL (needs our OpenGLLibrary in its Extensions folder)"},
	{"glgamma", TYPE_BOOLEAN, false,    "draw OpenGL through the gamma ramp programs set, as the video card did"},
	{"gamma", TYPE_BOOLEAN, false,      "show the guest's screen through the gamma ramp it sets, as the video card did (fades; SDL 3)"},
	{"gamepad", TYPE_BOOLEAN, false,    "offer the host's game controllers to InputSprocket (needs our driver in its Extensions folder)"},
	{"autodesktop", TYPE_BOOLEAN, false, "seamless mode: desktop mode while a program hides the guest's menu bar, as full-screen games do (macOS)"},
	{"seamlessmodes", TYPE_BOOLEAN, false, "seamless mode: offer programs the standard smaller screen sizes, shown scaled to fit (macOS)"},
	{"rightclick", TYPE_BOOLEAN, false, "send a host right-click to the guest as Control-click, for its contextual menus (Mac OS 9 has one button)"},
	{"windowsizes", TYPE_BOOLEAN, false, "window mode: offer the guest the standard sizes that fit on the display, as well as the display's size (not Windows)"},
	{"hostzone", TYPE_BOOLEAN, false,  "give the guest the host's time zone, and a city in it, in PRAM's location record at each start"},
	{"nocdrom", TYPE_BOOLEAN, false,    "don't install CD-ROM driver"},
	{"nonet", TYPE_BOOLEAN, false,      "don't use Ethernet"},
	{"nosound", TYPE_BOOLEAN, false,    "don't enable sound output"},
	{"nogui", TYPE_BOOLEAN, false,      "disable GUI"},
	{"noclipconversion", TYPE_BOOLEAN, false, "don't convert clipboard contents"},
	{"ignoresegv", TYPE_BOOLEAN, false, "ignore illegal memory accesses"},
	{"ignoreillegal", TYPE_BOOLEAN, false, "ignore illegal instructions"},
	{"strict", TYPE_STRING, false,      "true: stop at a guest fault, for diagnosis, whatever ignoresegv and ignoreillegal say; false: never (default: as built)"},
	{"jit", TYPE_BOOLEAN, false,        "enable JIT compiler"},
	{"jit68k", TYPE_BOOLEAN, false,     "enable 68k DR emulator"},
	{"keyboardtype", TYPE_INT32, false, "hardware keyboard type"},
	{"hardcursor", TYPE_BOOLEAN, false, "hardware mouse cursor"},
	{"hotkey", TYPE_INT32, false,       "hotkey modifier"},
	{"scale_nearest",TYPE_BOOLEAN,false,"nearest neighbor scaling"},
	{"scale_integer",TYPE_BOOLEAN,false,"integer scaling"},
	{"cpuclock", TYPE_INT32, 0,			"CPU clock [MHz] of system info"},
	{"yearofs", TYPE_INT32, 0,			"year offset"},
	{"dayofs", TYPE_INT32, 0,			"day offset"},
	{"mag_rate", TYPE_STRING, 0,			"rate of magnification"},
	{"gammaramp", TYPE_STRING, false,	"gamma ramp (on, off or fullscreen)"},
	{"swap_opt_cmd", TYPE_BOOLEAN, false,	"swap option and command key"},
	{"host_domain", TYPE_STRING, true,	"handle DNS requests for this domain on the host (slirp only)"},
	{"redir", TYPE_STRING, true,		"port forwarding for slirp"},
	{"title", TYPE_STRING, false,	"window title"},
	{"sound_buffer", TYPE_INT32, false,	"sound buffer length"},
	{"name_encoding", TYPE_INT32, false,	"file name encoding"},
	{"init_grab", TYPE_BOOLEAN, false,	"initially grabbing mouse"},
	{NULL, TYPE_END, false, NULL} // End of list
};

/*
 *  Set default values for preferences items
 */

void AddPrefsDefaults(void)
{
#ifndef PREFS_EDITOR
	SysAddSerialPrefs();
#endif
	PrefsAddInt32("bootdriver", 0);
	PrefsAddInt32("bootdrive", 0);
	PrefsAddInt32("ramsize", 16 * 1024 * 1024);
	PrefsAddInt32("frameskip", 1);	// SheepRazor: 60 redraws a second in window mode (upstream: 8, 7.5 a second)
#ifdef USE_SDL3
	PrefsAddBool("hardcursor", true);	// SheepRazor: the host draws the guest's pointer in window mode too, where it can show it exactly (upstream: false)
#endif
	PrefsAddBool("gfxaccel", true);
	PrefsAddBool("rave", false);
	PrefsAddBool("ravegpu", true);
	PrefsAddBool("opengl", false);
	PrefsAddBool("glgamma", true);
	PrefsAddBool("gamma", true);
	PrefsAddBool("gamepad", false);
	PrefsAddBool("autodesktop", true);
	PrefsAddBool("seamlessmodes", true);
	PrefsAddBool("rightclick", true);
	PrefsAddBool("windowsizes", true);
	PrefsAddBool("hostzone", true);
	PrefsAddBool("nocdrom", false);
	PrefsAddBool("nonet", false);
	PrefsAddBool("nosound", false);
	PrefsAddBool("nogui", false);
	PrefsAddBool("noclipconversion", false);
	PrefsAddBool("ignoresegv", true);
	// True: an illegal instruction is logged, the first at each place, and
	// stepped over. Strict mode (strict_mode.h) stops at one instead, and
	// has no default here: the build sets it where the prefs do not.
	PrefsAddBool("ignoreillegal", true);

#if USE_JIT || USE_AARCH64_JIT
	// JIT compiler specific options: on wherever this build has a JIT
	// (the dyngen JIT on x86 hosts, the AArch64 JIT on AArch64 hosts)
	PrefsAddBool("jit", true);
#else
	PrefsAddBool("jit", false);
#endif
	PrefsAddBool("jit68k", false);

	PrefsAddInt32("keyboardtype", 5);

#ifdef __APPLE__
	PrefsAddBool("swap_opt_cmd", false);
#else
	PrefsAddBool("swap_opt_cmd", true);
#endif
}
