#include <cstring>
#include <cstdint>
#include <zstd.h>

#include "ppsspp_config.h"

#include "Common/Log.h"
#include "Common/Render/TextureAtlas.h"

// The .meta file is little-endian (written by host tools). On a big-endian
// host (Xbox 360) every numeric field must be swapped after reading.
#if PPSSPP_BIG_ENDIAN
static uint32_t Swap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
static int SwapInt(int v) { return (int)Swap32((uint32_t)v); }
static float SwapFloat(float v) { uint32_t u; memcpy(&u, &v, sizeof(u)); u = Swap32(u); float r; memcpy(&r, &u, sizeof(r)); return r; }
static unsigned short SwapShort(unsigned short v) { return (unsigned short)((v >> 8) | (v << 8)); }
template<class T> static T SwapValue(T v) { return v; }
template<> int SwapValue<int>(int v) { return SwapInt(v); }
template<> uint32_t SwapValue<uint32_t>(uint32_t v) { return Swap32(v); }
template<> float SwapValue<float>(float v) { return SwapFloat(v); }
template<> unsigned short SwapValue<unsigned short>(unsigned short v) { return SwapShort(v); }
static void SwapFields(AtlasImage *im) {
	im->u1 = SwapFloat(im->u1); im->v1 = SwapFloat(im->v1); im->u2 = SwapFloat(im->u2); im->v2 = SwapFloat(im->v2);
	im->w = SwapInt(im->w); im->h = SwapInt(im->h);
}
static void SwapFields(AtlasCharRange *r) {
	r->start = SwapInt(r->start); r->end = SwapInt(r->end); r->result_index = SwapInt(r->result_index);
}
static void SwapFields(AtlasChar *c) {
	c->sx = SwapFloat(c->sx); c->sy = SwapFloat(c->sy); c->ex = SwapFloat(c->ex); c->ey = SwapFloat(c->ey);
	c->ox = SwapFloat(c->ox); c->oy = SwapFloat(c->oy); c->wx = SwapFloat(c->wx);
	c->pw = SwapShort(c->pw); c->ph = SwapShort(c->ph);
}
#endif

class ByteReader {
public:
	ByteReader(const uint8_t *data, size_t size) : data_(data), offset_(0), size_(size) {}

	template<class T>
	T Read() {
		_dbg_assert_(offset_ + sizeof(T) <= size_);
		T x;
		memcpy(&x, data_ + offset_, sizeof(T));
		offset_ += sizeof(T);
#if PPSSPP_BIG_ENDIAN
		x = SwapValue<T>(x);
#endif
		return x;
	}

	template<class T>
	void ReadInto(T *t) {
		_dbg_assert_(offset_ + sizeof(T) <= size_);
		memcpy(t, data_ + offset_, sizeof(T));
		offset_ += sizeof(T);
	}

	void ReadIntoBytes(void *dest, size_t count) {
		_dbg_assert_(offset_ + count <= size_);
		memcpy(dest, data_ + offset_, count);
		offset_ += count;
	}

	template<class T>
	T *ReadMultipleAlloc(size_t count, bool compressed) {
		T *t = new T[count];
		if (!compressed) {
			_dbg_assert_(offset_ + sizeof(T) * count <= size_);
			memcpy(t, data_ + offset_, sizeof(T) * count);
			offset_ += sizeof(T) * count;
		} else {
			uint32_t compressed_size = Read<uint32_t>();

			_dbg_assert_(offset_ + compressed_size <= size_);
			ZSTD_decompress(t, sizeof(T) * count, data_ + offset_, compressed_size);
			offset_ += compressed_size;
		}
#if PPSSPP_BIG_ENDIAN
		for (size_t i = 0; i < count; i++) {
			SwapFields(&t[i]);
		}
#endif
		return t;
	}

private:
	const uint8_t *data_;
	size_t offset_;
	size_t size_;
};

void Atlas::Clear() {
	num_images = 0;
	num_fonts = 0;
	delete[] images;
	delete[] fonts;
	images = nullptr;
	fonts = nullptr;
}

bool Atlas::LoadMeta(const uint8_t *data, size_t data_size) {
#if PPSSPP_TEMP_DIAG
	WARN_LOG(Log::G3D, "TEMP-DIAG LoadMeta enter size=%zu", data_size);
#endif
	ByteReader reader(data, data_size);

	// Read field-wise (not as one struct) so big-endian hosts swap correctly.
	AtlasHeader header;
	header.magic = reader.Read<int>();
	header.version = reader.Read<int>();
	header.numFonts = reader.Read<int>();
	header.numImages = reader.Read<int>();
#if PPSSPP_TEMP_DIAG
	WARN_LOG(Log::G3D, "TEMP-DIAG LoadMeta magic=%08x version=%d fonts=%d images=%d", header.magic, header.version, header.numFonts, header.numImages);
#endif
	if (header.magic != ATLAS_MAGIC) {
		return false;
	}

	Clear();

	num_images = header.numImages;
	num_fonts = header.numFonts;

	images = reader.ReadMultipleAlloc<AtlasImage>(num_images, header.version >= 1);
#if PPSSPP_TEMP_DIAG
	WARN_LOG(Log::G3D, "TEMP-DIAG LoadMeta images done");
#endif
	fonts = new AtlasFont[num_fonts];
	for (int i = 0; i < num_fonts; i++) {
#if PPSSPP_TEMP_DIAG
		WARN_LOG(Log::G3D, "TEMP-DIAG LoadMeta font %d", i);
#endif
		AtlasFontHeader font_header;
		font_header.padding = reader.Read<float>();
		font_header.height = reader.Read<float>();
		font_header.ascend = reader.Read<float>();
		font_header.distslope = reader.Read<float>();
		font_header.numRanges = reader.Read<int>();
		font_header.numChars = reader.Read<int>();
		reader.ReadIntoBytes(font_header.name, sizeof(font_header.name));
		fonts[i].padding = font_header.padding;
		fonts[i].height = font_header.height;
		fonts[i].ascend = font_header.ascend;
		fonts[i].distslope = font_header.distslope;
		fonts[i].numRanges = font_header.numRanges;
		fonts[i].numChars = font_header.numChars;
		fonts[i].ranges = reader.ReadMultipleAlloc<AtlasCharRange>(font_header.numRanges, header.version >= 1);
		fonts[i].charData = reader.ReadMultipleAlloc<AtlasChar>(font_header.numChars, header.version >= 1);
		memcpy(fonts[i].name, font_header.name, sizeof(font_header.name));
	}
#if PPSSPP_TEMP_DIAG
	WARN_LOG(Log::G3D, "TEMP-DIAG LoadMeta done fonts=%d", num_fonts);
#endif
	if (num_fonts > 0 && fonts[0].charData && fonts[0].numChars > 0 && fonts[0].ranges && fonts[0].numRanges > 0) {
		const AtlasChar &ch = fonts[0].charData[0];
		const AtlasCharRange &rg = fonts[0].ranges[0];
#if PPSSPP_TEMP_DIAG
		WARN_LOG(Log::G3D, "TEMP-DIAG font0 name=%.32s ranges=%d chars=%d range0=(%d,%d,%d) char0 uv=(%g,%g,%g,%g) off=(%g,%g) w=%g pw=%u ph=%u",
			fonts[0].name, fonts[0].numRanges, fonts[0].numChars, rg.start, rg.end, rg.result_index,
			ch.sx, ch.sy, ch.ex, ch.ey, ch.ox, ch.oy, ch.wx, ch.pw, ch.ph);
#endif
	}
	return true;
}

const AtlasFont *Atlas::getFont(FontID id) const {
	if (id.isInvalid())
		return nullptr;

	for (int i = 0; i < num_fonts; i++) {
		if (!strcmp(id.id, fonts[i].name))
			return &fonts[i];
	}
	return nullptr;
}

const AtlasImage *Atlas::getImage(ImageID name) const {
	if (name.isInvalid())
		return nullptr;

	for (int i = 0; i < num_images; i++) {
		if (name.id == images[i].name)
			return &images[i];
	}
	return nullptr;
}

bool Atlas::measureImage(ImageID id, float *w, float *h) const {
	const AtlasImage *image = getImage(id);
	if (image) {
		*w = (float)image->w;
		*h = (float)image->h;
		return true;
	} else {
		*w = 0.0f;
		*h = 0.0f;
		return false;
	}
}

const AtlasChar *AtlasFont::getChar(int utf32) const {
	for (int i = 0; i < numRanges; i++) {
		if (utf32 >= ranges[i].start && utf32 < ranges[i].end) {
			const AtlasChar *c = &charData[ranges[i].result_index + utf32 - ranges[i].start];
			if (c->ex == 0 && c->ey == 0)
				return nullptr;
			else
				return c;
		}
	}
	return nullptr;
}

Atlas::~Atlas() {
	delete[] images;
	delete[] fonts;
}

AtlasFont::~AtlasFont() {
	delete[] ranges;
	delete[] charData;
}
