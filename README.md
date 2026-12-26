# libdv
This filter reads DV video: that of MiniDV, Digital8 and DVCAM camcorders at 25 Mb/s, and DVCPRO50 and DVCPRO HD of television at 50 and 100 Mb/s, in 480, 576, 720 and 1080 lines. Raw files (.dv, .dif), the DV tracks of AVI and QuickTime files, and those of MXF files with mxfdmx. It also reads the sound inside the frames of raw files and of type-1 AVI files, 16-bit or 12-bit, but not in 720 lines.

DV at 25 Mb/s is decoded with [libdv](https://libdv.sourceforge.net/). DVCPRO50
(SMPTE ST 314) and DVCPRO HD (SMPTE ST 370), which it does not read, are decoded
by `dvcpro.c`, written after FFmpeg's decoder, whose tables it has. The pictures
are 4:2:2 and leave in 4:2:0. DVCPRO HD keeps fewer columns than it shows: 1280
or 1440 for 1920, 960 for 1280; the shape of the pixels says so to the player.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute libdv_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
