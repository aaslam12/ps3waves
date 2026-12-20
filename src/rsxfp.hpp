// Translates an RSX (NV40-class) fragment program from a Cg .fpo binary into GLSL 3.30, at run time.
//
// Used for the XMB background (lib/moyou/back_colours0.fpo in lines.qrc): instead of shipping a
// hand-written copy of Sony's shader, the renderer reads the user's own firmware and runs it as is.
// Covers the instruction subset the XMB shaders use; translate() returns false on anything else.
//
// Encoding (each 32-bit word is stored with its 16-bit halves swapped):
//   dst:  end:1 reg:6 fp16:1 setcc:1 mask:4 attr:4 tex:4 _:1 prec:2 op:6 nodst:1 sat:1
//   src0: type:2 reg:6 fp16:1 swz:8 neg:1 cond(lt,eq,gt):3 condswz:8 abs:1 setccidx:1 ccidx:1
//   src1: type:2 reg:6 fp16:1 swz:8 neg:1 abs:1 _:9 dstscale:3 op_bit6:1
//   src2: type:2 reg:6 fp16:1 swz:8 neg:1 abs:1 ...
// An instruction with a constant operand (type 2) is followed by 16 bytes holding that constant.
// Uniform parameters are constants the driver patches in place; the .fpo lists their offsets.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct RsxFragmentProgram
{
    std::string                             glsl;      // complete fragment shader (in vec2 vUV, out FragColor)
    std::vector<float>                      constants; // initial value of every constant slot (4 floats each)
    std::map<std::string, std::vector<int>> params;    // uniform name -> constant slots it patches
    std::map<std::string, int>              samplers;  // sampler name -> texture unit
};

namespace rsxfp
{
inline uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

inline uint32_t swap16(uint32_t w)
{
    return (w & 0xffff) << 16 | w >> 16;
}

inline std::string swz(uint32_t bits)
{
    std::string s = ".";
    for (int i = 0; i < 4; ++i)
        s += "xyzw"[(bits >> (2 * i)) & 3];
    return s;
}
} // namespace rsxfp

// tc0Expr: GLSL for the f[TEX0] input (vec4). varyings: read COL0/1 and TEX0..9 from the varyings a
// translated vertex program writes (vCOL0, vTEX0, ...; see rsxvp.hpp) instead of vUV.
inline bool translateRsxFragmentProgram(const std::vector<uint8_t> &fpo, RsxFragmentProgram &out, std::string &err,
                                        const char *tc0Expr = "vec4(vUV, 0.0, 1.0)", bool varyings = false)
{
    using namespace rsxfp;
    if (fpo.size() < 32)
        return err = "file too small", false;
    const uint8_t *d          = fpo.data();
    uint32_t       paramCount = be32(d + 12), paramArray = be32(d + 16), ucodeSize = be32(d + 24), ucode = be32(d + 28);
    if (ucode + ucodeSize > fpo.size() || paramArray + paramCount * 48 > fpo.size())
        return err = "bad header", false;

    // uniform params: name -> byte offsets of their embedded constants in the microcode
    std::map<uint32_t, std::string> constOwner;
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        const uint8_t *p   = d + paramArray + i * 48;
        uint32_t       res = be32(p + 4), nameOfs = be32(p + 16), embOfs = be32(p + 24);
        std::string    name = nameOfs < fpo.size() ? std::string((const char *)d + nameOfs) : "";
        if (res >= 0x800 && res < 0x810)
            out.samplers[name] = (int)(res - 0x800);
        if (embOfs && embOfs + 4 <= fpo.size())
        {
            uint32_t n = be32(d + embOfs);
            for (uint32_t k = 0; k < n && embOfs + 8 + 4 * k <= fpo.size(); ++k)
                constOwner[be32(d + embOfs + 4 + 4 * k)] = name;
        }
    }

    static const char *ATTR[16] = {"gl_FragCoord", "vec4(1.0)", "vec4(0.0)", "vec4(0.0)", nullptr,     "vec4(0.0)",
                                   "vec4(0.0)",    "vec4(0.0)", "vec4(0.0)", "vec4(0.0)", "vec4(0.0)", "vec4(0.0)",
                                   "vec4(0.0)",    "vec4(0.0)", "vec4(0.0)", "vec4(0.0)"};
    std::string        body;
    int                maxR = 0, maxH = 0, nConst = 0;
    bool               outH = false;
    uint32_t           pc   = 0;
    const uint8_t     *u    = d + ucode;
    // debugging aid: PS3W_FP_DEBUG="ADDR:EXPR" outputs EXPR (GLSL, vec4 args) after the instruction at ADDR
    int         dbgAddr = -1;
    bool        dbgDone = false;
    std::string dbgExpr;
    if (const char *dbg = std::getenv("PS3W_FP_DEBUG"))
    {
        dbgAddr = (int)std::strtol(dbg, nullptr, 16);
        if (const char *c = std::strchr(dbg, ':'))
            dbgExpr = c + 1;
    }
    while (pc + 16 <= ucodeSize)
    {
        uint32_t w[4];
        for (int i = 0; i < 4; ++i)
            w[i] = swap16(be32(u + pc + 4 * i));
        uint32_t    dst = w[0], s0 = w[1], s1 = w[2], s2 = w[3];
        uint32_t    instrAddr = pc;
        int         op        = (int)((dst >> 24) & 0x3f) | (int)(((s1 >> 31) & 1) << 6);
        bool        end       = dst & 1;
        int         rd        = (dst >> 1) & 0x3f;
        bool        fp16 = (dst >> 7) & 1, setcc = (dst >> 8) & 1, nodst = (dst >> 30) & 1, sat = (dst >> 31) & 1;
        int         mask = (dst >> 9) & 0xf, attr = (dst >> 13) & 0xf, tex = (dst >> 17) & 0xf;
        int         scale = (s1 >> 28) & 7;
        int         cond = (s0 >> 18) & 7, ccIdx = (s0 >> 31) & 1, setIdx = (s0 >> 30) & 1;
        std::string condSwz = swz((s0 >> 21) & 0xff);
        pc += 16;

        bool        usesConst = false;
        std::string cname;
        auto        src = [&](uint32_t sv, int k) -> std::string
        {
            int         type = sv & 3, idx = (sv >> 2) & 0x3f;
            bool        h = (sv >> 8) & 1, neg = (sv >> 17) & 1, ab = k == 0 ? (sv >> 29) & 1 : (sv >> 18) & 1;
            std::string r;
            if (type == 0)
            {
                r                 = (h ? "H" : "R") + std::to_string(idx);
                (h ? maxH : maxR) = std::max(h ? maxH : maxR, idx);
            }
            else if (type == 1 && varyings && attr >= 1 && attr <= 13 && attr != 3)
                r = attr <= 2 ? "vCOL" + std::to_string(attr - 1) : "vTEX" + std::to_string(attr - 4);
            else if (type == 1)
                r = attr == 4 ? std::string("(") + tc0Expr + ")" : std::string("(") + ATTR[attr] + ")";
            else if (type == 2)
            {
                usesConst = true;
                r         = "uC[" + std::to_string(nConst) + "]";
            }
            else
                return "vec4(0.0)";
            r += swz((sv >> 9) & 0xff);
            if (ab)
                r = "abs(" + r + ")";
            if (neg)
                r = "(-" + r + ")";
            return r;
        };
        std::string a = src(s0, 0), b = src(s1, 1), c = src(s2, 2);

        std::string e;
        switch (op)
        {
        case 0x00:
            e = "";
            break; // NOP
        case 0x01:
            e = a;
            break; // MOV
        case 0x02:
            e = a + " * " + b;
            break; // MUL
        case 0x03:
            e = a + " + " + b;
            break; // ADD
        case 0x04:
            e = a + " * " + b + " + " + c;
            break; // MAD
        case 0x05:
            e = "vec4(dot(" + a + ".xyz, " + b + ".xyz))";
            break; // DP3
        case 0x06:
            e = "vec4(dot(" + a + ", " + b + "))";
            break; // DP4
        case 0x08:
            e = "min(" + a + ", " + b + ")";
            break;
        case 0x09:
            e = "max(" + a + ", " + b + ")";
            break;
        case 0x0A:
            e = "vec4(lessThan(" + a + ", " + b + "))";
            break; // SLT
        case 0x0B:
            e = "vec4(greaterThanEqual(" + a + ", " + b + "))";
            break; // SGE
        case 0x0C:
            e = "vec4(lessThanEqual(" + a + ", " + b + "))";
            break; // SLE
        case 0x0D:
            e = "vec4(greaterThan(" + a + ", " + b + "))";
            break; // SGT
        case 0x0E:
            e = "vec4(notEqual(" + a + ", " + b + "))";
            break; // SNE
        case 0x0F:
            e = "vec4(equal(" + a + ", " + b + "))";
            break; // SEQ
        case 0x10:
            e = "fract(" + a + ")";
            break; // FRC
        case 0x11:
            e = "floor(" + a + ")";
            break; // FLR
        case 0x17:
            e = "texture(uTex" + std::to_string(tex) + ", " + a + ".xy)";
            break; // TEX
        case 0x1A:
            e = "vec4(1.0 / " + a + ".x)";
            break; // RCP
        case 0x1B:
            e = "vec4(inversesqrt(abs(" + a + ".x)))";
            break; // RSQ
        case 0x1C:
            e = "vec4(exp2(" + a + ".x))";
            break; // EX2
        case 0x1D:
            e = "vec4(log2(" + a + ".x))";
            break; // LG2
        case 0x1F:
            e = "mix(" + c + ", " + b + ", " + a + ")";
            break; // LRP
        case 0x22:
            e = "vec4(cos(" + a + ".x))";
            break; // COS
        case 0x23:
            e = "vec4(sin(" + a + ".x))";
            break; // SIN
        case 0x26:
            e = "vec4(pow(" + a + ".x, " + b + ".x))";
            break; // POW
        case 0x38:
            e = "vec4(dot(" + a + ".xy, " + b + ".xy))";
            break; // DP2
        case 0x3A:
            e = a + " / " + b + ".x";
            break; // DIV
        case 0x3B:
            e = a + " * inversesqrt(abs(" + b + ".x))";
            break; // DIVSQ
        case 0x3D:
        case 0x3E:
            e = "";
            break; // FENCT, FENCB
        default:
            return err = "unsupported RSX fragment opcode 0x" + std::to_string(op), false;
        }

        if (usesConst)
        {
            if (pc + 16 > ucodeSize)
                return err = "truncated constant", false;
            for (int i = 0; i < 4; ++i)
            {
                uint32_t bits = swap16(be32(u + pc + 4 * i));
                float    f;
                std::memcpy(&f, &bits, 4);
                out.constants.push_back(f);
            }
            auto it = constOwner.find(pc);
            if (it != constOwner.end())
                out.params[it->second].push_back(nConst);
            ++nConst;
            pc += 16;
        }

        if (!e.empty() && mask)
        {
            static const float SCALE[8] = {1, 2, 4, 8, 1, 0.5f, 0.25f, 0.125f};
            std::string        v        = "(" + e + ")";
            if (scale && scale != 4)
                v = "(" + v + " * " + std::to_string(SCALE[scale]) + ")";
            if (sat)
                v = "clamp(" + v + ", 0.0, 1.0)";
            body += "    t = " + v + ";\n";
            std::string dreg = nodst ? "" : std::string(fp16 ? "H" : "R") + std::to_string(rd);
            if (!nodst)
            {
                (fp16 ? maxH : maxR) = std::max(fp16 ? maxH : maxR, rd);
                if (rd == 0)
                    outH = fp16;
            }
            static const char *TEST[8] = {"false", "< 0.0", "== 0.0", "<= 0.0", "> 0.0", "!= 0.0", ">= 0.0", ""};
            for (int i = 0; i < 4; ++i)
            {
                if (!(mask >> i & 1))
                    continue;
                char        ch = "xyzw"[i];
                std::string st;
                if (!dreg.empty())
                    st += dreg + "." + ch + " = t." + ch + "; ";
                if (setcc)
                    st += "CC" + std::to_string(setIdx) + "." + ch + " = t." + ch + "; ";
                if (cond == 0)
                    continue;
                if (cond != 7)
                    st = "if (CC" + std::to_string(ccIdx) + "." + condSwz[1 + i] + " " + TEST[cond] + ") { " + st + "}";
                body += "    " + st + "\n";
            }
        }
        if (dbgAddr == (int)instrAddr && !dbgDone)
        {
            body += "    FragColor = vec4(" + dbgExpr + "); return;\n";
            dbgDone = true;
        }
        if (end)
            break;
    }

    std::string g = "#version 330 core\nout vec4 FragColor;\n";
    if (varyings)
    {
        for (int i = 0; i < 10; ++i)
            g += "in vec4 vTEX" + std::to_string(i) + ";\n";
        g += "in vec4 vCOL0;\nin vec4 vCOL1;\n";
    }
    else
        g += "in vec2 vUV;\n";
    g += "uniform vec4 uC[" + std::to_string(std::max(nConst, 1)) + "];\n";
    for (int i = 0; i < 16; ++i)
        g += "uniform sampler2D uTex" + std::to_string(i) + ";\n";
    g += "void main() {\n    vec4 t, CC0 = vec4(0.0), CC1 = vec4(0.0);\n";
    for (int i = 0; i <= maxR; ++i)
        g += "    vec4 R" + std::to_string(i) + " = vec4(0.0);\n";
    for (int i = 0; i <= maxH; ++i)
        g += "    vec4 H" + std::to_string(i) + " = vec4(0.0);\n";
    g += body;
    g += std::string("    FragColor = ") + (outH ? "H0" : "R0") + ";\n}\n";
    out.glsl = g;
    return true;
}
