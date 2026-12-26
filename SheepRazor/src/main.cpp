/*
 *  main.cpp - ROM patches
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

#include "main.h"
#include "version.h"
#include "prefs.h"
#include "prefs_editor.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "xpram.h"
#include "timer.h"
#include "adb.h"
#include "testctl.h"
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "scsi.h"
#include "video.h"
#include "audio.h"
#include "ether.h"
#include "serial.h"
#include "clip.h"
#include "extfs.h"
#include "sys.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "user_strings.h"
#include "vm_alloc.h"
#include "sigsegv.h"
#include "thunks.h"
#include "rave.h"
#include "opengl.h"
#include "gamepad.h"
#include "seamless.h"
#include "pseudo_kernel.h"

#include <time.h>

#define DEBUG 0
#include "debug.h"

#ifdef ENABLE_MON
#include "mon.h"

static uint32 sheepshaver_read_byte(uintptr adr)
{
	return ReadMacInt8(adr);
}

static void sheepshaver_write_byte(uintptr adr, uint32 b)
{
	WriteMacInt8(adr, b);
}
#endif


/*
 *  The guest's time zone is the host's. Its clock is the host's local
 *  time (TimerDateTime). Mac OS keeps its place in PRAM, the location
 *  record (ReadLocation, bytes 0xe4 to 0xef): latitude and longitude as
 *  Fracts of 90 degrees, then gmtDelta, local time less GMT in seconds in
 *  the low 24 bits, with daylight saving in bit 7 of the first byte. For
 *  the GMT dates of Mac OS Extended volumes, Mac OS 8.6 to 9.2.2 take the
 *  zone and its daylight-saving rules from the city at that latitude and
 *  longitude, not from gmtDelta; with no city there (all zeros, as in a
 *  new PRAM) they convert by nothing, and those files' dates were off by
 *  the host's zone. So each start writes the host's gmtDelta, and puts a
 *  city of the host's zone in the record, one with daylight saving in the
 *  same half of the year if the host has it, unless the record holds a
 *  place whose gmtDelta is one of the host's (a place chosen in the guest,
 *  or the one put here before). A zone with no city in the table keeps
 *  the guest's place (`hostzone false` leaves the record alone). Each
 *  city here is one the guest knows: a place
 *  that is no city of its own converts by nothing too, and Chicago,
 *  Phoenix, Johannesburg, Dubai, Adelaide and Auckland are none (to a
 *  few minutes of arc). Arizona gets Denver and South Australia Darwin,
 *  an hour off in their summers.
 */

struct zone_city {
	int16 std_min;		// standard time less GMT, minutes
	char dst;		// daylight saving: 0 none, 'N' in the northern summer, 'S' in the southern
	int16 lat, lon;		// minutes of arc, north and east positive
};

static const zone_city zone_cities[] = {
	{ -600,   0,  1279, -9472 },	// Honolulu
	{ -540, 'N',  3673, -8994 },	// Anchorage
	{ -480, 'N',  2043, -7095 },	// Los Angeles
	{ -420, 'N',  2384, -6299 },	// Denver
	{ -360, 'N',  1967, -5808 },	// Dallas
	{ -300, 'N',  2443, -4440 },	// New York
	{ -300,   0,   276, -4445 },	// Bogota
	{ -240, 'N',  2679, -3816 },	// Halifax
	{ -240, 'S', -2007, -4240 },	// Santiago
	{ -240,   0,   630, -4015 },	// Caracas
	{ -210, 'N',  2854, -3163 },	// St. John's
	{ -180,   0, -2076, -3503 },	// Buenos Aires
	{    0, 'N',  3090,    -7 },	// London
	{    0,   0,  3848, -1316 },	// Reykjavik
	{   60, 'N',  2932,   140 },	// Paris
	{   60,   0,   387,   204 },	// Lagos
	{  120, 'N',  2278,  1423 },	// Athens
	{  120,   0, -2035,  1105 },	// Cape Town
	{  180,   0,   -77,  2209 },	// Nairobi
	{  210,   0,  2141,  3085 },	// Tehran
	{  240,   0,  1468,  3262 },	// Abu Dhabi
	{  270,   0,  2071,  4151 },	// Kabul
	{  300,   0,  1492,  4021 },	// Karachi
	{  330,   0,  1136,  4370 },	// Bombay
	{  345,   0,  1662,  5119 },	// Kathmandu
	{  360,   0,  1423,  5424 },	// Dhaka
	{  420,   0,   825,  6031 },	// Bangkok
	{  480,   0,  1337,  6849 },	// Hong Kong
	{  540,   0,  2141,  8385 },	// Tokyo
	{  570,   0,  -748,  7850 },	// Darwin
	{  600, 'S', -2032,  9073 },	// Sydney
	{  600,   0, -1648,  9182 },	// Brisbane
	{  720, 'S', -2477, 10487 },	// Wellington
};

// Local time less GMT at t, in seconds, and whether it is daylight saving
static bool host_zone(time_t t, int32 *delta, int *dst, struct tm *local = NULL)
{
	struct tm lt, gt;
#ifdef WIN32
	struct tm *l = localtime(&t);
	if (l == NULL)
		return false;
	lt = *l;
	struct tm *g = gmtime(&t);
	if (g == NULL)
		return false;
	gt = *g;
#else
	if (localtime_r(&t, &lt) == NULL || gmtime_r(&t, &gt) == NULL)
		return false;
#endif
	int32 d = (lt.tm_hour - gt.tm_hour) * 3600 + (lt.tm_min - gt.tm_min) * 60 + (lt.tm_sec - gt.tm_sec);
	if (lt.tm_year != gt.tm_year)
		d += lt.tm_year > gt.tm_year ? 86400 : -86400;
	else
		d += (lt.tm_yday - gt.tm_yday) * 86400;
	*delta = d;
	*dst = lt.tm_isdst > 0;
	if (local)
		*local = lt;
	return true;
}

// The host's zone in the middle of the given month of the year of *now
static void host_zone_in(const struct tm *now, int mon, int32 *delta, int *dst)
{
	struct tm t = *now;
	t.tm_mon = mon;
	t.tm_mday = 15;
	t.tm_hour = 12;
	t.tm_min = t.tm_sec = 0;
	t.tm_isdst = -1;
	time_t when = mktime(&t);
	if (when == (time_t)-1 || !host_zone(when, delta, dst))
		*delta = 0x7fffffff, *dst = 0;
}

static void put_fract(int at, int32 minutes)
{
	int64 v = (int64)minutes * 0x40000000;
	uint32 f = (uint32)(int32)((v >= 0 ? v + 2700 : v - 2700) / 5400);	// 90 degrees are 5400 minutes
	XPRAM[at] = f >> 24;
	XPRAM[at + 1] = f >> 16;
	XPRAM[at + 2] = f >> 8;
	XPRAM[at + 3] = f;
}

static void set_guest_time_zone(void)
{
	int32 delta, d_jan, d_jul;
	int dst, dst_jan, dst_jul;
	struct tm lt;
	if (!host_zone(time(NULL), &delta, &dst, &lt))
		return;
	host_zone_in(&lt, 0, &d_jan, &dst_jan);
	host_zone_in(&lt, 6, &d_jul, &dst_jul);

	bool place = false;
	for (int i = 0x13e4; i < 0x13ec; i++)
		place |= XPRAM[i] != 0;
	int32 had = (XPRAM[0x13ed] << 16) | (XPRAM[0x13ee] << 8) | XPRAM[0x13ef];
	if (had & 0x800000)
		had -= 0x1000000;
	if (!place || (had != delta && had != d_jan && had != d_jul)) {
		char kind = dst_jul && !dst_jan ? 'N' : dst_jan && !dst_jul ? 'S' : 0;
		int std_min = (delta - (dst ? 3600 : 0)) / 60;
		const zone_city *c = NULL;
		for (size_t i = 0; i < sizeof(zone_cities) / sizeof(zone_cities[0]); i++) {
			if (zone_cities[i].std_min != std_min)
				continue;
			if (c == NULL || (zone_cities[i].dst == kind && c->dst != kind))
				c = &zone_cities[i];
		}
		if (c) {
			put_fract(0x13e4, c->lat);
			put_fract(0x13e8, c->lon);
		}
	}
	XPRAM[0x13ec] = dst ? 0x80 : 0x00;
	XPRAM[0x13ed] = (delta >> 16) & 0xff;
	XPRAM[0x13ee] = (delta >> 8) & 0xff;
	XPRAM[0x13ef] = delta & 0xff;
}


/*
 *  Initialize everything, returns false on error
 */

bool InitAll(const char *vmdir)
{
	// The services the core calls through tables (core_hooks.h) hand
	// them over, before the ROM is patched
	PkRegister();
	seamless::RegisterCoreHooks();

	// Load NVRAM
	XPRAMInit(vmdir);

	// Load XPRAM default values if signature not found
	if (XPRAM[0x130c] != 0x4e || XPRAM[0x130d] != 0x75
	 || XPRAM[0x130e] != 0x4d || XPRAM[0x130f] != 0x63) {
		D(bug("Loading XPRAM default values\n"));
		memset(XPRAM + 0x1300, 0, 0x100);
		XPRAM[0x130c] = 0x4e;	// "NuMc" signature
		XPRAM[0x130d] = 0x75;
		XPRAM[0x130e] = 0x4d;
		XPRAM[0x130f] = 0x63;
		XPRAM[0x1301] = 0x80;	// InternalWaitFlags = DynWait (don't wait for SCSI devices upon bootup)
		XPRAM[0x1310] = 0xa8;	// Standard PRAM values
		XPRAM[0x1311] = 0x00;
		XPRAM[0x1312] = 0x00;
		XPRAM[0x1313] = 0x22;
		XPRAM[0x1314] = 0xcc;
		XPRAM[0x1315] = 0x0a;
		XPRAM[0x1316] = 0xcc;
		XPRAM[0x1317] = 0x0a;
		XPRAM[0x131c] = 0x00;
		XPRAM[0x131d] = 0x02;
		XPRAM[0x131e] = 0x63;
		XPRAM[0x131f] = 0x00;
		XPRAM[0x1308] = 0x13;
		XPRAM[0x1309] = 0x88;
		XPRAM[0x130a] = 0x00;
		XPRAM[0x130b] = 0xcc;
		XPRAM[0x1376] = 0x00;	// OSDefault = MacOS
		XPRAM[0x1377] = 0x01;
		XPRAM[0x138a] = 0x25;	// Use PPC memory manager ("Modern Memory Manager")
	}

	// Set boot volume
	int16 i16 = PrefsFindInt32("bootdrive");
	XPRAM[0x1378] = i16 >> 8;
	XPRAM[0x1379] = i16 & 0xff;
	i16 = PrefsFindInt32("bootdriver");
	XPRAM[0x137a] = i16 >> 8;
	XPRAM[0x137b] = i16 & 0xff;

	// With hostzone false the record stays as the guest, or an earlier
	// start, left it
	if (PrefsFindBool("hostzone"))
		set_guest_time_zone();

	// Create BootGlobs at top of Mac memory
	memset(RAMBaseHost + RAMSize - 4096, 0, 4096);
	BootGlobsAddr = RAMBase + RAMSize - 0x1c;
	WriteMacInt32(BootGlobsAddr - 5 * 4, RAMBase + RAMSize);	// MemTop
	WriteMacInt32(BootGlobsAddr + 0 * 4, RAMBase);				// First RAM bank
	WriteMacInt32(BootGlobsAddr + 1 * 4, RAMSize);
	WriteMacInt32(BootGlobsAddr + 2 * 4, (uint32)-1);			// End of bank table

	// Init thunks
	if (!ThunksInit())
		return false;

	// Init drivers
	SonyInit();
	DiskInit();
	CDROMInit();
	SCSIInit();

	// Init external file system
	ExtFSInit(); 

	// Init ADB
	ADBInit();

	// Init audio
	AudioInit();

	// Init network
	EtherInit();

	// Init serial ports
	SerialInit();

	// Init Time Manager
	TimerInit();

	// Init clipboard
	ClipInit();

	// Init video
	if (!VideoInit())
		return false;

	// Scripted test control (off unless the "testctl" pref is set)
	TestCtlInit();

	// Install ROM patches
	if (!PatchROM()) {
		ErrorAlert(GetString(STR_UNSUPPORTED_ROM_TYPE_ERR));
		return false;
	}

	// Initialize Kernel Data
	Mac_memset(KERNEL_DATA_BASE, 0, sizeof(KernelData));
	if (ROMType == ROMTYPE_NEWWORLD) {
		uint32 of_dev_tree = SheepMem::Reserve(4 * sizeof(uint32));
		Mac_memset(of_dev_tree, 0, 4 * sizeof(uint32));
		uint32 vector_lookup_tbl = SheepMem::Reserve(128);
		uint32 vector_mask_tbl = SheepMem::Reserve(64);
		Mac_memset(KERNEL_DATA_BASE + 0xb80, 0x3d, 0x80);
		Mac_memset(vector_lookup_tbl, 0, 128);
		Mac_memset(vector_mask_tbl, 0, 64);
		WriteMacInt32(KERNEL_DATA_BASE + 0xb80, ROMBase);
		WriteMacInt32(KERNEL_DATA_BASE + 0xb84, of_dev_tree);			// OF device tree base
		WriteMacInt32(KERNEL_DATA_BASE + 0xb90, vector_lookup_tbl);
		WriteMacInt32(KERNEL_DATA_BASE + 0xb94, vector_mask_tbl);
		WriteMacInt32(KERNEL_DATA_BASE + 0xb98, ROMBase);				// OpenPIC base
		WriteMacInt32(KERNEL_DATA_BASE + 0xbb0, 0);						// ADB base
		WriteMacInt32(KERNEL_DATA_BASE + 0xc20, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc24, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc30, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc34, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc38, 0x00010020);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc3c, 0x00200001);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc40, 0x00010000);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc50, RAMBase);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc54, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf60, PVR);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf64, CPUClockSpeed);			// clock-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf68, BusClockSpeed);			// bus-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf6c, TimebaseSpeed);			// timebase-frequency
	} else if (ROMType == ROMTYPE_GOSSAMER) {
		WriteMacInt32(KERNEL_DATA_BASE + 0xc80, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc84, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc90, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc94, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc98, 0x00010020);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc9c, 0x00200001);
		WriteMacInt32(KERNEL_DATA_BASE + 0xca0, 0x00010000);
		WriteMacInt32(KERNEL_DATA_BASE + 0xcb0, RAMBase);
		WriteMacInt32(KERNEL_DATA_BASE + 0xcb4, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf60, PVR);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf64, CPUClockSpeed);			// clock-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf68, BusClockSpeed);			// bus-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf6c, TimebaseSpeed);			// timebase-frequency
	} else {
		WriteMacInt32(KERNEL_DATA_BASE + 0xc80, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc84, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc90, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc94, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc98, 0x00010020);
		WriteMacInt32(KERNEL_DATA_BASE + 0xc9c, 0x00200001);
		WriteMacInt32(KERNEL_DATA_BASE + 0xca0, 0x00010000);
		WriteMacInt32(KERNEL_DATA_BASE + 0xcb0, RAMBase);
		WriteMacInt32(KERNEL_DATA_BASE + 0xcb4, RAMSize);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf80, PVR);
		WriteMacInt32(KERNEL_DATA_BASE + 0xf84, CPUClockSpeed);			// clock-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf88, BusClockSpeed);			// bus-frequency
		WriteMacInt32(KERNEL_DATA_BASE + 0xf8c, TimebaseSpeed);			// timebase-frequency
	}

	// Initialize extra low memory
	D(bug("Initializing Low Memory...\n"));
	Mac_memset(0, 0, 0x3000);
	WriteMacInt32(XLM_SIGNATURE, FOURCC('B','a','a','h'));			// Signature to detect SheepShaver
	WriteMacInt32(XLM_KERNEL_DATA, KernelDataAddr);					// For trap replacement routines
	WriteMacInt32(XLM_PVR, PVR);									// Theoretical PVR
	WriteMacInt32(XLM_BUS_CLOCK, BusClockSpeed);					// For DriverServicesLib patch
	WriteMacInt16(XLM_EXEC_RETURN_OPCODE, M68K_EXEC_RETURN);		// For Execute68k() (RTS from the executed 68k code will jump here and end 68k mode)
	WriteMacInt32(XLM_ZERO_PAGE, SheepMem::ZeroPage());				// Pointer to read-only page with all bits set to 0
#if !EMULATED_PPC
#ifdef SYSTEM_CLOBBERS_R2
	WriteMacInt32(XLM_TOC, (uint32)TOC);							// TOC pointer of emulator
#endif
#ifdef SYSTEM_CLOBBERS_R13
	WriteMacInt32(XLM_R13, (uint32)R13);							// TLS register
#endif
#endif

	WriteMacInt32(XLM_ETHER_AO_GET_HWADDR, NativeFunction(NATIVE_ETHER_AO_GET_HWADDR));	// Low level ethernet driver functions
	WriteMacInt32(XLM_ETHER_AO_ADD_MULTI, NativeFunction(NATIVE_ETHER_AO_ADD_MULTI));
	WriteMacInt32(XLM_ETHER_AO_DEL_MULTI, NativeFunction(NATIVE_ETHER_AO_DEL_MULTI));
	WriteMacInt32(XLM_ETHER_AO_SEND_PACKET, NativeFunction(NATIVE_ETHER_AO_SEND_PACKET));

	WriteMacInt32(XLM_ETHER_INIT, NativeFunction(NATIVE_ETHER_INIT));	// DLPI ethernet driver functions
	WriteMacInt32(XLM_ETHER_TERM, NativeFunction(NATIVE_ETHER_TERM));
	WriteMacInt32(XLM_ETHER_OPEN, NativeFunction(NATIVE_ETHER_OPEN));
	WriteMacInt32(XLM_ETHER_CLOSE, NativeFunction(NATIVE_ETHER_CLOSE));
	WriteMacInt32(XLM_ETHER_WPUT, NativeFunction(NATIVE_ETHER_WPUT));
	WriteMacInt32(XLM_ETHER_RSRV, NativeFunction(NATIVE_ETHER_RSRV));
	WriteMacInt32(XLM_VIDEO_DOIO, NativeFunction(NATIVE_VIDEO_DO_DRIVER_IO));
	RaveInit();															// RAVE drawing engine
	WriteMacInt32(XLM_RAVE_ENTRY, RaveEntry());
	GLInit();															// OpenGL
	VideoSetGammaListener(GLGammaChanged);
	WriteMacInt32(XLM_OPENGL_ENTRY, GLEntry());
	GamepadInit();														// Game controllers for InputSprocket
	WriteMacInt32(XLM_GAMEPAD_ENTRY, GamepadEntry());
	D(bug("Low Memory initialized\n"));

#if ENABLE_MON
	// Initialize mon
	mon_init();
	mon_read_byte = sheepshaver_read_byte;
	mon_write_byte = sheepshaver_write_byte;
#endif

	return true;
}

void CDROMOpenDone() {
	// At this point, any initial CD-ROM drives have been added to the drive queue.
	if (ROMType == ROMTYPE_NEWWORLD) {
		// The PRAM boot device setting has no apparent effect,
		// but we can achieve a boot with the specified device by reordering the drive queue ourselves.
		int bootdriver = PrefsFindInt32("bootdriver");
		if (bootdriver) {
			MoveDrivesFromDriverToFront(bootdriver);
		}
	}
}

/*
 *  Deinitialize everything
 */

void ExitAll(void)
{
	// No more commands from test scripts: they read what goes away below
	// and the guest's memory, which the caller releases next
	TestCtlExit();

#if ENABLE_MON
	// Deinitialize mon
	mon_exit();
#endif

	// Save NVRAM
	XPRAMExit();

	// Exit clipboard
	ClipExit();

	// Exit Time Manager
	TimerExit();

	// Exit serial
	SerialExit();

	// Exit network
	EtherExit();

	// Exit audio
	AudioExit();

	// Exit ADB
	ADBExit();

	// Exit game controllers
	GamepadExit();

	// Exit video
	VideoExit();

	// Exit external file system
	ExtFSExit();

	// Exit drivers
	SCSIExit();
	CDROMExit();
	DiskExit();
	SonyExit();

	// Delete thunks
	ThunksExit();
}


/*
 *  Patch things after system startup (gets called by disk driver accRun routine)
 */

void PatchAfterStartup(void)
{
	ExecuteNative(NATIVE_VIDEO_INSTALL_ACCEL);
	InstallExtFS();
}
