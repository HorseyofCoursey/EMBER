// Drop-in replacement for ESP8266Audio 1.9.7's AudioFileSourceID3.
//
// Why it exists: the library's parser reads ID3v2.4 frame sizes as plain
// 32-bit integers, but v2.4 stores them "syncsafe" (7 bits per byte). Any
// frame of 128+ bytes -- in practice TMCL musician credits or a long title --
// gets the wrong size, the parser lands mid-data, reads a garbage frame size
// of hundreds of millions, and spins that many iterations before playback
// starts (30s+ track starts, or a watchdog crash). The library also reads
// every tag byte one at a time, including the ~50-150KB of embedded cover art.
//
// This version decodes v2.2/v2.3/v2.4 sizes correctly, validates every frame
// header against the remaining tag size (stopping instead of guessing), seeks
// past frames it doesn't need, and records where the embedded picture (APIC
// / PIC) lives so loadAlbumArt() can decode exactly that instead of scanning
// the file for image-like bytes.
//
// The metadata callback contract is unchanged: same type strings, same
// "isUnicode = encoding byte == 1", value truncated to 63 bytes, and a final
// ("eof", false, "id3") call.
#ifndef _AUDIOFILESOURCEID3EMBER_H
#define _AUDIOFILESOURCEID3EMBER_H

#include <Arduino.h>
#include "AudioFileSource.h"

class AudioFileSourceID3Ember : public AudioFileSource
{
  public:
    AudioFileSourceID3Ember(AudioFileSource *src);
    virtual ~AudioFileSourceID3Ember() override;

    virtual uint32_t read(void *data, uint32_t len) override;
    virtual bool seek(int32_t pos, int dir) override;
    virtual bool close() override;
    virtual bool isOpen() override;
    virtual uint32_t getSize() override;
    virtual uint32_t getPos() override;

    // True once the tag (if any) has been parsed -- i.e. after the first read().
    bool parsed() const { return checked; }
    // Absolute file offset/length of the embedded picture's image bytes.
    // Valid only when hasPicture() is true.
    bool hasPicture() const { return picLen > 0; }
    uint32_t pictureOffset() const { return picOffset; }
    uint32_t pictureLength() const { return picLen; }

  private:
    void parseTag(uint32_t tagStart, const uint8_t *hdr);

    AudioFileSource *src;
    bool checked;
    uint32_t picOffset;
    uint32_t picLen;
};

#endif
