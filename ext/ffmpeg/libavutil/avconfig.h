/* Written by FFmpeg's configure in a normal build. Kept by hand here, see ext/ffmpeg/README.md. */
#ifndef AVUTIL_AVCONFIG_H
#define AVUTIL_AVCONFIG_H
#if defined(__PPC__) || defined(__powerpc__) || defined(__PPC64__) || defined(__powerpc64__)
#define AV_HAVE_BIGENDIAN 1
#else
#define AV_HAVE_BIGENDIAN 0
#endif
#define AV_HAVE_FAST_UNALIGNED 0
#define AV_HAVE_INCOMPATIBLE_LIBAV_ABI 0
#endif /* AVUTIL_AVCONFIG_H */
