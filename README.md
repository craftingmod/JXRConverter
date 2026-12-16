<h1 align="center">
<img src="https://raw.githubusercontent.com/zmz125000/LocalViewer-art/refs/heads/master/JXRConverter.svg" width="200" alt="JXRConverter">
<br>JXRConverter<br>
  
</h1>
<p align="center">
  <a href="https://github.com/zmz125000/JXRConverter/actions/workflows/release.yml">
    <img src="https://github.com/zmz125000/JXRConverter/actions/workflows/release.yml/badge.svg" alt="Github Actions">
  </a>
  <a href="#license">
    <img src="https://img.shields.io/badge/license-MIT%20%2B%20GPLv3-blue" alt="MIT and GPLv3 notices">
  </a>
  <a href="https://github.com/zmz125000/JXRConverter/releases">
    <img src="https://img.shields.io/github/v/release/zmz125000/JXRConverter" alt="Release">
  </a>
  <a href="https://github.com/zmz125000/JXRConverter/issues">
    <img src="https://img.shields.io/github/issues/zmz125000/JXRConverter" alt="Issues">
  </a>
</p>
<p align="center">
  <a href="https://github.com/zmz125000/JXRConverter/releases/latest">
    <img src="https://img.shields.io/github/downloads/zmz125000/JXRConverter/latest/total?label=Latest%20Downloads&labelColor=27303D&color=0D1117&logo=github&logoColor=FFFFFF&style=flat" alt="Github Actions">
  </a>
  <a href="https://github.com/zmz125000/JXRConverter/releases">
    <img src="https://img.shields.io/github/downloads/zmz125000/JXRConverter/total?label=Total%20Downloads&labelColor=27303D&color=0D1117&logo=github&logoColor=FFFFFF&style=flat" alt="LICENSE">
  </a>
</p>
<p>
A C++17 image conversion library and CLI extracted from LocalViewer.<br>
It handles HDR images conversion (static, gif, video) with custom built tone mapper and color management.  <br>
https://github.com/zmz125000/LocalViewer  
</p>

JXRConverter is a HDR image converter that  
renders accurate SDR base images from HDR sources,    
while preserving wide color gamut, with built-in color management  
then outputs to JPG/AVIF Gain Map Ultra HDR and more.   

Supported HDR formats: JPG, PNG, JXR, JXL, HEIF, AVIF, OpenEXR, Radiance HDR, PFM, TIFF and RAW.  

special thanks to  [MPCVR](https://github.com/Aleksoid1978/VideoRenderer/) and [SKIV](https://github.com/SpecialKO/SKIV) for the best HDR to SDR tone mappers.

#### The app uses piecewise tone mapping (customized skiv) for HDR to SDR conversion, the results are much better than tools like Xbox Game Bar built-in PNG.  

<img width="800" alt="download" src="https://github.com/user-attachments/assets/f8fcd4e1-6401-4010-afe7-5232cf5da598" />

### Usage
1. JXR is an editable 16-bit linear format, it can be compressed to 2MB scRGB JXL while keeping the editable data (gamma encoded formats like JPG and HDR10/PQ is not very editable).  
2. Gain Map is an ISO HDR format that combines SDR base images with gain map layers, it works on all devices but is resource heavy for HDR display pipeline and use more disk space and RAM with less color precision (8/10-bit+ 8/10-bit).  
3. Linear and scRGB (linear srgb) are best for image editors and preserve full dynamic range.  
4. PQ and HLG are standard HDR formats for viewing, the whole image is encoded to HDR so very friendly for rendering and future-proof compared to gain map.  
5. Google Chrome handles Wide color gamut, PQ, HLG and Gain Map well.
6. Android and iPhone camera apps use gain map.
7. Many websites only accept sRGB SDR images, use sRGB clamp for exporting.

### Features:  
1. Convert OpenEXR, Radiance HDR/RGBE/XYZE, PFM, floating-point/LogLuv TIFF, JXR, JXL, RAW to JPG/AVIF gain map (Ultra HDR/ISO 21496-1) and AVIF/JXL scRGB, HLG and PQ HDR.
2. Creates accurate SDR JPGs from HDR sources by preserving the "untouched" SDR range (0-203 nits) from HDR sources to sRGB SDR.
3. Convert/Compress JPEG/HEIF/AVIF HDR photos to JPEG/AVIF gain map.
4. Generic image conversion/compression.
5. Support auto color management, keeping source wide color gamut and color tag.
6. JXR HDR images with scRGB 80 nits SDR white are rebased to 203 nits for UHDR SDR base image.
7. RAW images are processed and output as scRGB, Linear HDR or PQ HDR with BT.2020 color.
8. Gain map reconstruction mode, reverse gain map to F32 for Linear and PQ outputs.
9. Float32 high quality image processing.
10. File listing with ultra fast thumbnails.
11. HDR boost rendering for RAW images.

See [port status](docs/port-status.md) for the supported scope and remaining work.
See the [conversion matrix](docs/conversion-matrix.md) for input classes, output formats and processing paths.

<a href="https://github.com/zmz125000/JXRConverter/releases">
<img alt="Get it on GitHub" src="https://github.com/zmz125000/LocalViewer-art/blob/master/get-it-on-github.svg" width="200px"/>
</a>

<img width="2587" height="1726" alt="Screenshot 2026-11-18 200403_result" src="https://github.com/user-attachments/assets/1387bd0d-26b7-4b2d-b5b9-9dfd3db69a77" />
<img width="1920" height="1080" alt="JXRConverter JXR JPG HDR sample" src="https://github.com/zmz125000/LocalViewer-art/blob/master/Screenshots/PRAGMATA%204_21_2026%2010_24_50%20PM_low_gainmap.jpg?raw=true" />
<img width="1920" height="1080" alt="JXRConverter JXR JPG HDR sample" src="https://github.com/zmz125000/LocalViewer-art/blob/master/Screenshots/S.T.A.L.K.E.R.%202_%20Heart%20of%20Chornobyl%20%20%2011_23_2025%2010_04_32%20AM_low_gainmap.jpg?raw=true" />

## Build

Requires CMake 3.22+, a C/C++17 compiler, Git, and NASM on x86. Ninja is recommended. Dependencies are pinned and built from source; see [dependency versions](docs/dependencies.md). The initial build needs network access.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target jxrconvert -j 6
```

## CLI usage

```sh
build/jxrconvert INPUT OUTPUT --target TARGET [OPTIONS]
```

- Use [preservation mode](#preservation-mode) (default) to keep the source encoding and compatible metadata.
- Use [process mode](#process-mode) to resize, adjust exposure, change the transfer function, or tone-map HDR to SDR.

```sh
# Keep the existing gain map when converting JPEG to AVIF.
build/jxrconvert input-hdr.jpg output.avif --target avif-gainmap --preset high

# Tone-map an HDR screenshot to SDR and limit the longest edge to 2048 pixels.
build/jxrconvert input.jxr output.jpg --mode process --target jpeg --sdr-tone-map --max-edge 2048
```

Run `build/jxrconvert --help` for all options. Use different files for input and output.
Add `--overwrite` to replace an existing file only after conversion succeeds.

### Format specification

| Output | `--target` values |
|---|---|
| Standard formats | `jpeg`, `jxl`, `avif`, `png`, `webp` |
| SDR base with an HDR gain map | `jpeg-gainmap`, `jxl-gainmap`, `avif-gainmap` |
| Linear HDR or scRGB | `jxl-linear`, `jxl-scrgb` |
| PQ HDR | `jxl-pq`, `avif-pq`, `png-hdr` (alias `png-pq`) |
| HLG HDR | `jxl-hlg`, `avif-hlg`, `png-hlg` |

Explicit PQ and HLG targets and still-image `jxl-gainmap` require `--mode process`.
To keep an existing transfer function, use a compatible standard target in preservation mode.
For example, `--target png` can retain PQ or HLG.

- **WebP** supports 8-bit SDR, lossy and lossless presets, alpha, ICC profiles, and optional EXIF. Use process mode for HDR input.
- **PNG** keeps integer samples, source profiles, and straight alpha for preservation and unedited SDR exports. Pixel edits use float32. Use process mode to render gain maps or extended-range floating-point HDR.
- **PNG depth** defaults to 8 bits for 8-bit sources and 16 bits for deeper sources or processed PQ/HLG. To force a depth independently of the quality preset, use `--png-depth 8 --no-auto-bit-depth` or `--png-depth 16 --no-auto-bit-depth`.

<details>
<summary>How PNG, JXL, and AVIF encode HLG</summary>

The encoders take display-linear float32 RGB (1.0 = 203 nits) and apply the inverse BT.2100 OOTF followed by the HLG OETF.
They use the same 1,000-nit reference display and gamma 1.2 as the decoders and clip values outside the HLG range.
JXL records a 1,000-nit intensity target. PNG and AVIF carry HLG CICP tags.

</details>

### Animated images

```sh
build/jxrconvert input.gif output.avif --target avif --animated --preset high
build/jxrconvert input.avif output.png --target png --animated
build/jxrconvert input.webp output.jxl --target jxl --animated --mode process --max-edge 1024
```

`--animated` writes a single animated file from GIF, WebP, APNG, AVIF, JXL, or HEIF sequences (C++ API: `ConversionSession::convert_animation`).
Without `--animated`, animated inputs produce numbered files such as `output_frame_000001.avif`.

- **Supported targets**: `avif`, `jxl`, `png` (APNG), and `webp`, including applicable HDR variants.
- **Timing and looping**: Frame delays and playback count carry over automatically. Missing or zero delays use 100 ms; GIF files without a loop extension play once. AVIF and JXL use microsecond ticks, WebP uses milliseconds (and can merge identical frames), and APNG uses fractions with 16-bit fields.
- **Animated AVIF**: Defaults to full-range `4:4:4` and uses lossless alpha, including at odd dimensions. Use `--transparency-background white-remove-alpha` or `black-remove-alpha` to flatten transparency.
- **Restrictions**: Requires an animated input. Does not support JPEG, gain-map targets, `--jpeg-transcoding`, or `--keep-exif`. Use `--overwrite` to replace an existing file after successful encoding.

### Preservation mode

`--mode preserve` keeps the source transfer function, color profile, and transferable gain maps.
It skips linearization, tone mapping, and HDR reconstruction. Pixel edits and unsupported conversions fail.

```sh
# Transfer an existing AVIF gain map to JPEG.
build/jxrconvert input-hdr.avif output.jpg --target jpeg-gainmap --preset high

# Keep the source PQ transfer function.
build/jxrconvert input-pq.jxl output.avif --target avif --preset lossless

# Pass compressed SDR JPEG coefficients directly to libjxl and retain EXIF.
build/jxrconvert input.jpg output.jxl --target jxl --jpeg-transcoding --keep-exif
```

Codec quantization and changes in color space or bit depth can still alter sample values.
JPEG output remains lossy even with `--preset lossless`.
For `--jpeg-transcoding`, use an SDR JPEG without a gain map and omit exposure and resize options.

### Process mode

`--mode process` uses linear-light pixels for edits. The target selects SDR or HDR.
When converting SDR to PQ, reference white stays at 203 nits.

```sh
# Reconstruct HDR from an existing gain map and export linear JXL.
build/jxrconvert input-hdr.avif output.jxl --mode process --target jxl-linear \
  --gain-map-reconstruction full

# Lower exposure by half a stop before encoding PQ.
build/jxrconvert input.jxl output.avif --mode process --target avif-pq --exposure -0.5

# Keep Display P3 primaries while changing the transfer function to PQ.
build/jxrconvert p3.png output.avif --mode process --target avif-pq --export-color-space preserve
```

#### Size and color space

`--max-edge PIXELS` limits the longer side while preserving the aspect ratio. It never enlarges the image.
Use `--export-color-space preserve` with `--mode process` to keep the source gamut while editing pixels.

| `--export-color-space` | Behavior in process mode |
|---|---|
| `auto` (default) | Use BT.2020 for PQ and HLG. Keep supported source primaries for SDR. Warn if a custom profile requires a fallback. |
| `preserve` | Keep the source gamut even when changing the transfer function. Fail if the gamut cannot be retained. |
| `srgb`, `display-p3`, `bt2020` | Convert linear RGB to the requested primaries. Keep the HDR transfer function and brightness range. |

`--srgb-clamp` is an alias for `--export-color-space srgb`.
See the [color and size examples](docs/conversion-matrix.md#color-and-size-in-process-pixels-mode) for scRGB, gain maps, and option conflicts.

#### HDR to SDR tone mapping

SDR exports clip highlights above 203 nits by default. Add `--sdr-tone-map` to compress highlights.
The same mapping applies to the SDR base of new JPEG and AVIF gain maps.
Creating a gain map from SDR cannot recover missing highlight detail.

```sh
# Compress HDR highlights with MPCVR for an SDR WebP.
build/jxrconvert input.jxr output.webp --mode process --target webp \
  --sdr-tone-map --sdr-tone-mapper mpcvr
```

| `--sdr-tone-mapper` | Behavior |
|---|---|
| `skiv-custom` (default) | Apply SKIV’s ICtCp intensity and chroma curve using the selected shoulder and HDR range. Pixels below the shoulder stay unchanged. |
| `skiv` | Use SKIV’s original export settings with a 120-nit PQ target, 10,000-nit cap, 1.18 intensity exponent, and 99.94th-percentile luminance. |
| `skiv-manual` | Adjust shadows, midtones, and highlights in HDR before applying the custom SKIV curve. |
| `mpcvr` | Use the measured image peak, fixed 203-nit SDR white, and MPCVR’s own spline and color mapping. The encoder applies its usual SDR transfer function and profile. |
| `logarithmic`, `extended-reinhard`, `reinhard` | Apply the selected curve with adjustable tonal and color controls. |

**Shoulder and HDR range** apply to all mappers except `skiv` and `mpcvr`.

- `--sdr-shoulder` sets the fraction of SDR white below which pixels stay unchanged.
- `--sdr-hdr-range` caps the HDR range at the specified luminance in nits. A lower image peak takes precedence.
- `--sdr-auto-hdr-range` uses the image peak without the manual cap.

**Tonal and color controls** apply to `skiv-manual`, `logarithmic`, `extended-reinhard`, and `reinhard`.

- By default, the automatic tone curve dims bright HDR midtones while preserving shadows, peak highlights, and dark or SDR scenes. Use `--no-sdr-auto-tone-curve` with `--sdr-midtones` for manual control.
- `--sdr-shadows` and `--sdr-highlights` remain manual even when the automatic curve is enabled.
- `--sdr-color-mapping ictcp` compresses ICtCp intensity and reduces highlight chroma to fit the working gamut.

#### RAW processing

| `--raw-mode` | HDR rendering |
|---|---|
| `source` (default) | Follow sensor headroom up to 10,000 nits. |
| `boost` | Expand highlights toward a default target of 1,500 nits. |
| `custom` | Use the supplied RAW adjustments. |

RAW adjustment flags select `custom` automatically unless you specify `--raw-mode`.

```sh
build/jxrconvert camera.dng output.avif --mode process --target avif-gainmap \
  --raw-exposure 0.5 --raw-wb kelvin --raw-kelvin 6000 \
  --raw-highlight-stops 1 --raw-shoulder 0.6 --raw-target-nits 1500
```

### Quality and performance

`--preset` accepts `high` (default), `medium`, `low`, `lossless`, or `custom`.
Any option in the table selects `custom` automatically and conflicts with an explicit non-custom preset.

| Option | Effect |
|---|---|
| `--quality 1..100` | Set JPEG, AVIF, or WebP quality. |
| `--jxl-distance 0..3` | Set JPEG XL distance. Lower values favor fidelity. |
| `--jxl-effort 1..10` | Set JPEG XL encoding effort. Lower values favor speed. Lossless float32 uses at least 4 to preserve pixel values. |
| `--avif-depth BITS` | Set the maximum AVIF bit depth to 8, 10, or 12. |
| `--downsize-gainmap` | Halve the gain map dimensions. |

The following options work with any quality preset:

| Option | Effect |
|---|---|
| `--avif-speed 0..10` | Set encoder speed for still and animated AVIF (default `6`, `0` is slowest; libaom treats `9` and `10` identically). |
| `--avif-chroma 444\|420\|422` | Set color sampling for still and animated AVIF. Omit to keep defaults (`4:4:4` for animation, original sampling for preserved still AVIF). Lossless AVIF only accepts `444`. Monochrome, alpha, and gain-map planes keep their own sampling. |
| `--threads N` | Set the codec CPU budget per conversion (`0` for automatic selection). |

### Transparency

| `--transparency-background` | Effect |
|---|---|
| `black` (default), `white` | Fill transparent areas in JPEG with the selected color. Other formats retain alpha where supported. |
| `black-remove-alpha`, `white-remove-alpha` | Flatten every format against the selected background in linear light. |

To flatten a transparent gain-map source, use `--mode process --gain-map-reconstruction full`.

See the [conversion matrix](docs/conversion-matrix.md) for supported input and output combinations.
The [Desktop GUI](docs/desktop-gui.md) offers the same background choices below **Gain map reconstruction**.
In the **Custom** quality panel, **JXL effort** set to **Auto** uses the encoding mode’s default.

## Thanks

- [libultrahdr](https://github.com/google/libultrahdr)
- [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo)
- [libjxl](https://github.com/libjxl/libjxl) and [skcms](https://skia.org/docs/user/skcms/)
- [libavif](https://github.com/AOMediaCodec/libavif), [libaom](https://aomedia.googlesource.com/aom/), and [dav1d](https://code.videolan.org/videolan/dav1d)
- [libheif](https://github.com/strukturag/libheif) and [libde265](https://github.com/strukturag/libde265)
- [LibRaw](https://github.com/LibRaw/LibRaw)
- [JPEG XR](https://github.com/bvibber/jpegxr)
- [libpng](https://github.com/pnggroup/libpng), [libwebp](https://github.com/webmproject/libwebp), [libtiff](https://gitlab.com/libtiff/libtiff), and [zlib](https://github.com/madler/zlib)
- [stb_image](https://github.com/nothings/stb)
- [Exiv2](https://github.com/Exiv2/exiv2)
- [Qt](https://www.qt.io/)
- [SKIV](https://github.com/SpecialKO/SKIV)

## links
Those links are unrelated to the project.
- [Pictureflect Photo Viewer](https://pictureflect.com/)
- [Special K Image Viewer](https://github.com/SpecialKO/SKIV)
- [HDRFrame](https://apps.microsoft.com/detail/9p4ngn61cr4t)
- [jxr2uhdr](https://github.com/tfx2001/jxr2uhdr/)
- [HDR2gainmapApp](https://github.com/vastunghia/HDR2gainmapApp)
- [Win11 HDR sRGB fix](https://github.com/HiBluey/Fuck-sRGB)

## License

JXRConverter’s original code is licensed under [MIT](LICENSE). The MPCVR tone mapper is licensed under GPLv3. Distributions of the combined engine and apps are covered by [GPLv3](COPYING). [Third-party notices](NOTICE)
