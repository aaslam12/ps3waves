// Reader for the PS3 VSH ".qrc" resource container (e.g. dev_flash/vsh/resource/qgl/lines.qrc).
//
// Layout (reverse engineered from lines.qrc, all integers big-endian):
//   "QRCC" u32 uncompressed_size, then a zlib stream  -> decompresses to a "QRCF" image.
//   QRCF header (offset 4..):  u32 version, toc_off, toc_size, names_off, names_size,
//                              strtab_off, strtab_size, 4 x unused, data_off, data_size
//   TOC is an element tree ("qrc" > "file-table" > "file"). Each "file" element carries two
//   attributes encoded as  (attr_name_off, type, a, b):
//       "src" type 6: a = offset into data,  b = size
//       "id"  type 7: a = offset into names table; each name entry is u32 + C string.
//   strtab holds the element/attribute names ("qrc", "file-table", "file", "src", "id").
#pragma once

#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class Qrc
{
  public:
    bool load(const std::string &path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f)
            return false;
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), {});
        if (raw.size() < 8)
            return false;

        std::vector<uint8_t> d;
        if (std::memcmp(raw.data(), "QRCC", 4) == 0)
        {
            uLongf outLen = be32(raw.data() + 4);
            d.resize(outLen);
            if (uncompress(d.data(), &outLen, raw.data() + 8, raw.size() - 8) != Z_OK)
                return false;
            d.resize(outLen);
        }
        else
            d = std::move(raw);

        if (d.size() < 0x38 || std::memcmp(d.data(), "QRCF", 4) != 0)
            return false;

        uint32_t tocOff = be32(&d[0x08]), tocSize = be32(&d[0x0c]);
        uint32_t namesOff = be32(&d[0x10]), namesSize = be32(&d[0x14]);
        uint32_t strOff = be32(&d[0x18]), strSize = be32(&d[0x1c]);
        uint32_t dataOff = be32(&d[0x30]), dataSize = be32(&d[0x34]);
        if (tocOff + tocSize > d.size() || namesOff + namesSize > d.size() || strOff + strSize > d.size() ||
            dataOff + dataSize > d.size())
            return false;

        // Find the attribute-name offsets for "src" and "id" in the string table.
        int32_t srcAttr = -1, idAttr = -1;
        for (uint32_t i = 0; i < strSize;)
        {
            const char *s = reinterpret_cast<const char *>(&d[strOff + i]);
            size_t      n = strnlen(s, strSize - i);
            if (n == 3 && std::strcmp(s, "src") == 0)
                srcAttr = (int32_t)i;
            if (n == 2 && std::strcmp(s, "id") == 0)
                idAttr = (int32_t)i;
            i += (uint32_t)n + 1;
        }
        if (srcAttr < 0 || idAttr < 0)
            return false;

        for (uint32_t i = 0; i + 32 <= tocSize; i += 4)
        {
            const uint8_t *w = &d[tocOff + i];
            if (be32(w) != (uint32_t)srcAttr || be32(w + 4) != 6 || be32(w + 16) != (uint32_t)idAttr ||
                be32(w + 20) != 7)
                continue;
            uint32_t off = be32(w + 8), size = be32(w + 12), nameOff = be32(w + 24);
            if (off + size > dataSize || nameOff + 4 >= namesSize)
                continue;
            const char *name = reinterpret_cast<const char *>(&d[namesOff + nameOff + 4]);
            std::string key(name, strnlen(name, namesSize - nameOff - 4));
            files_[key].assign(d.begin() + dataOff + off, d.begin() + dataOff + off + size);
        }
        return !files_.empty();
    }

    const std::vector<uint8_t> *get(const std::string &name) const
    {
        auto it = files_.find(name);
        return it == files_.end() ? nullptr : &it->second;
    }

    // ".mnu" files are text: "#MNU_1.0" then lines of "NAME:type:value".
    std::map<std::string, float> mnu(const std::string &name) const
    {
        std::map<std::string, float> out;
        const auto                  *f = get(name);
        if (!f)
            return out;
        std::istringstream ss(std::string(f->begin(), f->end()));
        std::string        line;
        while (std::getline(ss, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\0'))
                line.pop_back();
            size_t a = line.find(':'), b = line.rfind(':');
            if (a == std::string::npos || a == b)
                continue;
            out[line.substr(0, a)] = std::stof(line.substr(b + 1));
        }
        return out;
    }

    // Top mip of an uncompressed 32-bit DDS, returned as RGBA8 rows (row 0 = top).
    bool dds(const std::string &name, int &w, int &h, std::vector<uint8_t> &rgba) const
    {
        const auto *f = get(name);
        if (!f || f->size() < 128 || std::memcmp(f->data(), "DDS ", 4) != 0)
            return false;
        h = (int)le32(f->data() + 12);
        w = (int)le32(f->data() + 16);
        if (le32(f->data() + 88) != 32 || f->size() < 128 + (size_t)w * h * 4)
            return false;
        rgba.resize((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; ++i) // stored B,G,R,A
        {
            const uint8_t *p = f->data() + 128 + i * 4;
            rgba[i * 4 + 0]  = p[2];
            rgba[i * 4 + 1]  = p[1];
            rgba[i * 4 + 2]  = p[0];
            rgba[i * 4 + 3]  = p[3];
        }
        return true;
    }

    // Uncompressed 24/32-bit TGA, returned as RGBA8 (bottom-up as stored).
    bool tga(const std::string &name, int &w, int &h, std::vector<uint8_t> &rgba) const
    {
        const auto *f = get(name);
        if (!f || f->size() < 18 || (*f)[2] != 2)
            return false;
        w            = (*f)[12] | ((*f)[13] << 8);
        h            = (*f)[14] | ((*f)[15] << 8);
        int    bpp   = (*f)[16] / 8;
        size_t start = 18 + (*f)[0];
        if ((bpp != 3 && bpp != 4) || f->size() < start + (size_t)w * h * bpp)
            return false;
        rgba.resize((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; ++i)
        {
            const uint8_t *p = f->data() + start + i * bpp;
            rgba[i * 4 + 0]  = p[2];
            rgba[i * 4 + 1]  = p[1];
            rgba[i * 4 + 2]  = p[0];
            rgba[i * 4 + 3]  = bpp == 4 ? p[3] : 255;
        }
        return true;
    }

  private:
    static uint32_t be32(const uint8_t *p)
    {
        return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
    }

    static uint32_t le32(const uint8_t *p)
    {
        return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0];
    }

    std::map<std::string, std::vector<uint8_t>> files_;
};
