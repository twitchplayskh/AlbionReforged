// Faster decompression for streamed game data.
//
// Fable decompresses world data with a statically linked zlib 1.2.1 (2003) on its main thread
// while the player moves between areas; each chunk cost 7-12 ms and showed up as frame spikes.
// The game's inflateInit_/inflate/inflateReset/inflateEnd entry points are redirected to
// zlib-ng (zlib-compatible API, same z_stream layout, SIMD adler32 and inflate), which decodes
// the same bytes to the same output several times faster. Deflate (saving) is untouched.
//
// Installed from DllMain, before any game code runs, so every stream is created by zlib-ng.
// A stream zlib-ng did not create is still passed to the game's original code.
// Off switch: [Compatibility] FastInflate=0 in FableVulkanEnhanced.ini.
#pragma once

namespace fve {
void InstallFastInflate();
}
