// See AudioFileSourceID3Ember.h for why this replaces the library's
// AudioFileSourceID3. Structure follows ESP8266Audio 1.9.7's version so the
// two are easy to compare; the parsing itself is rewritten.
#include "AudioFileSourceID3Ember.h"

namespace {

// Bounded reader over the tag body. `remaining` counts raw tag bytes, so no
// read or skip can ever run past the end of the tag -- the library's version
// keeps looping on -1 bytes instead, which is the 30-second spin.
struct TagReader {
  AudioFileSource *src;
  int32_t remaining;
  bool unsync;       // tag-level unsynchronisation: 0xFF 0x00 -> 0xFF
  int savedByte = -1;

  TagReader(AudioFileSource *s, int32_t len, bool u) : src(s), remaining(len), unsync(u) {}

  int getByte() {
    if (savedByte >= 0) { int s = savedByte; savedByte = -1; return s; }
    if (remaining <= 0) return -1;
    uint8_t c;
    remaining--;
    if (src->read(&c, 1) != 1) { remaining = 0; return -1; }
    if (!unsync || c != 0xFF || remaining <= 0) return c;
    uint8_t d;
    remaining--;
    if (src->read(&d, 1) != 1) { remaining = 0; return c; }
    if (d != 0x00) savedByte = d;
    return c;
  }

  // Reads exactly n bytes; false if the tag (or file) ends first.
  bool read(uint8_t *buf, int32_t n) {
    if (n <= 0) return true;
    if (!unsync) {
      if (n > remaining) return false;
      uint32_t got = src->read(buf, n);
      remaining -= n;
      return got == (uint32_t)n;
    }
    for (int32_t i = 0; i < n; i++) {
      int b = getByte();
      if (b < 0) return false;
      buf[i] = (uint8_t)b;
    }
    return true;
  }

  void skip(int32_t n) {
    if (n <= 0) return;
    if (!unsync) {
      if (n > remaining) n = remaining;
      src->seek(n, SEEK_CUR);
      remaining -= n;
      return;
    }
    while (n-- > 0 && getByte() >= 0) {}
  }
};

uint32_t syncsafe32(const uint8_t *b) {
  return ((uint32_t)(b[0] & 0x7f) << 21) | ((uint32_t)(b[1] & 0x7f) << 14) |
         ((uint32_t)(b[2] & 0x7f) << 7)  |  (uint32_t)(b[3] & 0x7f);
}
uint32_t be32(const uint8_t *b) {
  return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

bool validFrameIdChar(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

// Text frames forwarded to the metadata callback -- the same set, with the
// same type strings, as the library's parser.
const char *textFrameType(const uint8_t *id, int rev) {
  if (rev == 2) {
    if (!memcmp(id, "TAL", 3)) return "Album";
    if (!memcmp(id, "TT2", 3)) return "Title";
    if (!memcmp(id, "TP1", 3)) return "Performer";
    if (!memcmp(id, "TYE", 3)) return "Year";
    if (!memcmp(id, "TRK", 3)) return "track";
    if (!memcmp(id, "TPA", 3)) return "Set";
    if (!memcmp(id, "POP", 3)) return "Popularimeter";
    return nullptr;
  }
  if (!memcmp(id, "TALB", 4)) return "Album";
  if (!memcmp(id, "TIT2", 4)) return "Title";
  if (!memcmp(id, "TPE1", 4)) return "Performer";
  if (!memcmp(id, "TYER", 4)) return "Year";
  if (!memcmp(id, "TRCK", 4)) return "track";
  if (!memcmp(id, "TPOS", 4)) return "Set";
  if (!memcmp(id, "POPM", 4)) return "Popularimeter";
  if (!memcmp(id, "TCMP", 4)) return "Compilation";
  return nullptr;
}

// Finds where the image bytes start inside an APIC (v2.3/2.4) or PIC (v2.2)
// frame body, given its first `n` bytes. Returns the offset, or -1 if the
// header doesn't fit in `n` bytes or is malformed.
int pictureDataStart(const uint8_t *h, int n, int rev, int &picType) {
  if (n < 2) return -1;
  uint8_t enc = h[0];
  int i = 1;
  if (rev == 2) {
    i = 4;                               // 3-byte image format ("JPG")
  } else {
    while (i < n && h[i] != 0) i++;      // MIME type, NUL-terminated Latin-1
    if (i >= n) return -1;
    i++;
  }
  if (i >= n) return -1;
  picType = h[i++];
  if (enc == 1 || enc == 2) {            // UTF-16 description: 00 00 terminator
    while (i + 1 < n && !(h[i] == 0 && h[i + 1] == 0)) i += 2;
    if (i + 1 >= n) return -1;
    return i + 2;
  }
  while (i < n && h[i] != 0) i++;        // Latin-1 / UTF-8 description
  if (i >= n) return -1;
  return i + 1;
}

}  // namespace

AudioFileSourceID3Ember::AudioFileSourceID3Ember(AudioFileSource *src)
{
  this->src = src;
  this->checked = false;
  this->picOffset = 0;
  this->picLen = 0;
}

AudioFileSourceID3Ember::~AudioFileSourceID3Ember()
{
}

uint32_t AudioFileSourceID3Ember::read(void *data, uint32_t len)
{
  if (checked) {
    return src->read(data, len);
  }
  checked = true;
  // <10 bytes initial read, not enough space to check header
  if (len < 10) return src->read(data, len);

  uint32_t tagStart = src->getPos();
  uint8_t *buff = reinterpret_cast<uint8_t*>(data);
  int ret = src->read(data, 10);
  if (ret < 10) return ret;
  if ((buff[0] != 'I') || (buff[1] != 'D') || (buff[2] != '3') || (buff[3] > 0x04) || (buff[3] < 0x02) || (buff[4] != 0)) {
    cb.md("eof", false, "id3");
    return 10 + src->read(buff + 10, len - 10);
  }

  uint8_t hdr[10];
  memcpy(hdr, buff, sizeof(hdr));   // `data` gets overwritten by the audio read below
  parseTag(tagStart, hdr);

  // use callback function to signal end of tags and beginning of content.
  cb.md("eof", false, "id3");
  return src->read(data, len);
}

void AudioFileSourceID3Ember::parseTag(uint32_t tagStart, const uint8_t *hdr)
{
  const int rev = hdr[3];
  const uint8_t flags = hdr[5];
  const int32_t tagSize = (int32_t)syncsafe32(hdr + 6);
  const bool unsync = flags & 0x80;
  const bool exthdr = (rev >= 3) && (flags & 0x40);
  const bool footer = (rev == 4) && (flags & 0x10);
  const uint32_t audioStart = tagStart + 10 + tagSize + (footer ? 10 : 0);

  TagReader r(src, tagSize, unsync);

  bool ok = true;
  if (exthdr) {
    uint8_t b[4];
    if (!r.read(b, 4)) ok = false;
    else if (rev == 4) {                       // syncsafe, counts its own 4 bytes
      int32_t ehsz = (int32_t)syncsafe32(b);
      if (ehsz < 4 || ehsz - 4 > r.remaining) ok = false; else r.skip(ehsz - 4);
    } else {                                   // v2.3: plain, excludes its own 4 bytes
      int32_t ehsz = (int32_t)be32(b);
      if (ehsz < 0 || ehsz > r.remaining) ok = false; else r.skip(ehsz);
    }
  }

  const int idLen = (rev == 2) ? 3 : 4;
  const int frameHdrLen = (rev == 2) ? 6 : 10;
  int keptPicType = -1;

  while (ok && r.remaining >= frameHdrLen) {
    uint8_t fh[10];
    if (!r.read(fh, frameHdrLen)) break;
    if (fh[0] == 0) break;                     // padding: nothing more to read
    bool idOk = true;
    for (int i = 0; i < idLen; i++) if (!validFrameIdChar(fh[i])) idOk = false;
    if (!idOk) break;                          // garbage: stop rather than guess

    int32_t fs;
    uint8_t fmtFlags = 0;
    if (rev == 2) {
      fs = ((int32_t)fh[3] << 16) | ((int32_t)fh[4] << 8) | fh[5];
    } else if (rev == 4) {
      // Spec says syncsafe; a few old writers stored plain sizes in v2.4.
      // A syncsafe value never has a high bit set, so that tells them apart.
      bool plain = (fh[4] | fh[5] | fh[6] | fh[7]) & 0x80;
      fs = (int32_t)(plain ? be32(fh + 4) : syncsafe32(fh + 4));
      fmtFlags = fh[9];
    } else {
      fs = (int32_t)be32(fh + 4);
      fmtFlags = fh[9];
    }
    if (fs <= 0 || fs > r.remaining) break;

    bool frameUnsync = false;
    if (rev == 3) {
      if (fmtFlags & 0xC0) { r.skip(fs); continue; }          // compressed / encrypted
      if (fmtFlags & 0x20) { r.skip(1); fs -= 1; }            // grouping id
    } else if (rev == 4) {
      if (fmtFlags & 0x0C) { r.skip(fs); continue; }          // compressed / encrypted
      if (fmtFlags & 0x40) { r.skip(1); fs -= 1; }            // grouping id
      if (fmtFlags & 0x01) { r.skip(4); fs -= 4; }            // data length indicator
      frameUnsync = fmtFlags & 0x02;
    }
    if (fs <= 0) continue;

    const char *type = textFrameType(fh, rev);
    if (type) {
      int enc = r.getByte();
      if (enc < 0) break;
      int32_t n = fs - 1;
      char value[64];
      int32_t take = n < (int32_t)sizeof(value) - 1 ? n : (int32_t)sizeof(value) - 1;
      if (!r.read((uint8_t*)value, take)) break;
      value[take] = 0;
      r.skip(n - take);
      cb.md(type, enc == 1, value);
      continue;
    }

    bool isPic = (rev == 2) ? !memcmp(fh, "PIC", 3) : !memcmp(fh, "APIC", 4);
    if (isPic && !unsync && !frameUnsync) {
      uint32_t bodyPos = src->getPos();
      uint8_t head[256];
      int32_t headLen = fs < (int32_t)sizeof(head) ? fs : (int32_t)sizeof(head);
      if (!r.read(head, headLen)) break;
      int picType = 0;
      int start = pictureDataStart(head, headLen, rev, picType);
      // Keep the first picture, unless a later one is the front cover (3).
      if (start > 0 && start < fs && (picLen == 0 || (picType == 3 && keptPicType != 3))) {
        picOffset = bodyPos + start;
        picLen = fs - start;
        keptPicType = picType;
      }
      r.skip(fs - headLen);
      continue;
    }

    r.skip(fs);
  }

  // Wherever parsing stopped, audio starts right after the tag.
  src->seek(audioStart, SEEK_SET);
}

bool AudioFileSourceID3Ember::seek(int32_t pos, int dir)
{
  return src->seek(pos, dir);
}

bool AudioFileSourceID3Ember::close()
{
  return src->close();
}

bool AudioFileSourceID3Ember::isOpen()
{
  return src->isOpen();
}

uint32_t AudioFileSourceID3Ember::getSize()
{
  return src->getSize();
}

uint32_t AudioFileSourceID3Ember::getPos()
{
  return src->getPos();
}
