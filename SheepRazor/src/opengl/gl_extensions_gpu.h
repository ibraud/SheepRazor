/*
 *  gl_extensions_gpu.h - The extensions whose drawing side is done
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 */

#ifndef GL_EXTENSIONS_GPU_H
#define GL_EXTENSIONS_GPU_H

#include <stddef.h>

// Extensions that Apple's OpenGL 1.2.4 names in GL_EXTENSIONS and whose
// state and drawing answer as Apple's software renderer was measured to
// (tools/gl/mkglstate.py), but for what the notes say. Nothing includes
// this yet: it is here for the table of extensions that glGetString
// reads, to set these on from.
namespace gl {

struct GpuExtension {
	const char *name;
	const char *note;		// What differs from Apple's, or NULL
};

const GpuExtension gpu_extensions[] = {
	{"GL_ARB_multitexture", "two units, by the ARB's rules. Apple's renderer did not draw unit 1 as the ARB says in our probes"},
	{"GL_EXT_blend_color", NULL},		// The colour is kept and given back; glBlendFunc refuses the constant factors, as Apple's
	{"GL_EXT_blend_minmax", "Apple's applies the blend factors to GL_MIN_EXT and GL_MAX_EXT; the GPU, as the extension says, does not"},
	{"GL_EXT_blend_subtract", "Apple's draws 255 where a subtraction goes below 0; we draw 0"},
	{"GL_EXT_texture_env_add", NULL},
	{"GL_ARB_texture_env_add", NULL},
	{"GL_EXT_texture_lod_bias", NULL},
	{"GL_EXT_rescale_normal", NULL},
	{"GL_SGIS_texture_edge_clamp", NULL},
	{"GL_EXT_clip_volume_hint", NULL},	// A hint: kept and given back
	{"GL_APPLE_specular_vector", NULL},
	{"GL_APPLE_transform_hint", NULL}	// A hint: kept and given back
};

}

#endif
