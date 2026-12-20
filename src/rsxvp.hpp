// Translates an RSX (NV40-class) vertex program from a Cg .vpo binary into GLSL 3.30, at run time.
//
// Used for the XMB sparkles (lib/particles/particles_{quads,second}.vpo in lines.qrc): like the
// background's fragment program (rsxfp.hpp), the renderer reads the user's own firmware and runs
// it as is instead of shipping a copy of Sony's shader. Covers the instruction subset the XMB
// shaders use (no branches, no relative addressing); translate returns false on anything else.
//
// Encoding: 4 big-endian words per instruction (field names as in RPCS3's RSXVertexProgram.h):
//   D0: addr_swz:2 cond_swz_w,z,y,x:2 each cond:3 cond_test:1 cond_upd0:1 dst_tmp:6 abs0,1,2:1
//       addr_sel:1 cond_sel:1 sat:1 idx_input:1 _:1 cond_upd1:1 vec_result:1 _:1
//   D1: src0_hi:8 input:4 const:10 vec_op:5 sca_op:5
//   D2: src2_hi:6 src1:17 src0_lo:9
//   D3: end:1 idx_const:1 dst:5 sca_dst_tmp:6 vec_mask w,z,y,x sca_mask w,z,y,x src2_lo:11
//   src: type:2 (1 temp, 2 input, 3 const) tmp:6 swz w,z,y,x:2 each neg:1
// The vector and scalar halves issue together: both read their sources before either writes.
// ADD reads src0 and src2. Scalar ops read src2. Vector results go to an output register when
// vec_result is set, to a temp unless dst_tmp is 0x3f; scalar results go to an output when
// sca_dst_tmp is 0x3f. Both can update a condition register and be predicated on one.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

struct RsxVertexProgram
{
    std::string                glsl;      // complete vertex shader (in vN, out vTEX0..9 / vCOL0,1)
    std::vector<int>           regs;      // constant register held by each uniform slot uVC[i]
    std::vector<float>         constants; // initial value of every slot (4 floats each; internal constants)
    std::map<std::string, int> params;    // uniform name -> constant register (resIndex)
    std::map<std::string, int> attribs;   // input name -> attribute index

    int slotOf(int reg) const
    {
        for (size_t i = 0; i < regs.size(); ++i)
            if (regs[i] == reg)
                return (int)i;
        return -1;
    }
};

// GLSL varyings shared by translated vertex and fragment programs.
inline std::string rsxVaryings(const char *qual)
{
    std::string s;
    for (int i = 0; i < 10; ++i)
        s += std::string(qual) + " vec4 vTEX" + std::to_string(i) + ";\n";
    s += std::string(qual) + " vec4 vCOL0;\n" + qual + " vec4 vCOL1;\n";
    return s;
}

namespace rsxvp
{
inline uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
} // namespace rsxvp

// overrides: constant register -> GLSL vec4 expression used instead of that register ("$C" in it stands
// for the register's own uniform, e.g. to replace one component per vertex). prelude: extra GLSL
// (uniforms, functions) placed before main().
inline bool translateRsxVertexProgram(const std::vector<uint8_t> &vpo, RsxVertexProgram &out, std::string &err,
                                      const std::map<int, std::string> &overrides = {}, const std::string &prelude = "")
{
    using namespace rsxvp;
    if (vpo.size() < 32)
        return err = "file too small", false;
    const uint8_t *d          = vpo.data();
    uint32_t       paramCount = be32(d + 12), paramArray = be32(d + 16), ucodeSize = be32(d + 24), ucode = be32(d + 28);
    if (ucode + ucodeSize > vpo.size() || paramArray + paramCount * 48 > vpo.size())
        return err = "bad header", false;

    std::map<int, std::vector<float>> internal; // constant register -> value
    for (uint32_t i = 0; i < paramCount; ++i)
    {
        const uint8_t *p   = d + paramArray + i * 48;
        uint32_t       res = be32(p + 4), var = be32(p + 8), resIndex = be32(p + 12), nameOfs = be32(p + 16),
                       defOfs = be32(p + 20);
        std::string    name   = nameOfs < vpo.size() ? std::string((const char *)d + nameOfs) : "";
        if (var == 0x1005 && res >= 0x841 && res < 0x851)
            out.attribs[name] = (int)(res - 0x841);
        else if ((var == 0x1006 || var == 0x1007) && resIndex < 512)
        {
            if (var == 0x1006)
                out.params[name] = (int)resIndex;
            if (defOfs && defOfs + 16 <= vpo.size())
            {
                std::vector<float> v(4);
                for (int k = 0; k < 4; ++k)
                {
                    uint32_t b = be32(d + defOfs + 4 * k);
                    std::memcpy(&v[k], &b, 4);
                }
                internal[(int)resIndex] = v;
            }
        }
    }

    static const char *VOP[32]  = {"NOP", "MOV", "MUL", "ADD", "MAD", "DP3", "DPH", "DP4", "DST", "MIN", "MAX", "SLT",
                                   "SGE", "ARL", "FRC", "FLR", "SEQ", "SFL", "SGT", "SLE", "SNE", "STR", "SSG", "TXL"};
    static const char *OUTN[17] = {"oHPOS", "oCOL0", "oCOL1", "oBFC0", "oBFC1", "oFOG",  "oPSZ",  "oTEX0", "oTEX1",
                                   "oTEX2", "oTEX3", "oTEX4", "oTEX5", "oTEX6", "oTEX7", "oTEX8", "oTEX9"};
    static const char *TEST[8]  = {"false", "< 0.0", "== 0.0", "<= 0.0", "> 0.0", "!= 0.0", ">= 0.0", ""};

    std::map<int, int> slot; // constant register -> uniform slot
    std::set<int>      inputs;
    int                maxR = 0;
    std::string        body;
    const uint8_t     *u = d + ucode;
    for (uint32_t pc = 0; pc + 16 <= ucodeSize; pc += 16)
    {
        uint32_t D0 = be32(u + pc), D1 = be32(u + pc + 4), D2 = be32(u + pc + 8), D3 = be32(u + pc + 12);
        int      dstTmp = (D0 >> 15) & 0x3f, ccSel = (D0 >> 25) & 1;
        bool     sat = (D0 >> 26) & 1, vecResult = (D0 >> 30) & 1;
        bool     ctest = (D0 >> 13) & 1, cupd = ((D0 >> 14) & 1) && ((D0 >> 29) & 1);
        int      cond    = (D0 >> 10) & 7;
        int      cswz[4] = {(int)(D0 >> 8) & 3, (int)(D0 >> 6) & 3, (int)(D0 >> 4) & 3, (int)(D0 >> 2) & 3};
        int      inp = (D1 >> 8) & 0xf, cst = (D1 >> 12) & 0x3ff;
        int      sop = (D1 >> 27) & 0x1f, vop = (D1 >> 22) & 0x1f;
        uint32_t s[3]   = {((D1 & 0xff) << 9) | (D2 >> 23), (D2 >> 6) & 0x1ffff, ((D2 & 0x3f) << 11) | (D3 >> 21)};
        bool     abs[3] = {(bool)((D0 >> 21) & 1), (bool)((D0 >> 22) & 1), (bool)((D0 >> 23) & 1)};
        bool     end    = D3 & 1;
        int      dst = (D3 >> 2) & 0x1f, scaTmp = (D3 >> 7) & 0x3f;
        int      vmask = (int)((D3 >> 16) & 1) | (int)((D3 >> 15) & 1) << 1 | (int)((D3 >> 14) & 1) << 2 |
                         (int)((D3 >> 13) & 1) << 3;
        int      smask = (int)((D3 >> 20) & 1) | (int)((D3 >> 19) & 1) << 1 | (int)((D3 >> 18) & 1) << 2 |
                         (int)((D3 >> 17) & 1) << 3;
        if ((D3 >> 1) & 1 || (D0 >> 27) & 1)
            return err = "relative addressing not supported", false;

        auto src = [&](int k) -> std::string
        {
            uint32_t    v    = s[k];
            int         type = v & 3, idx = (v >> 2) & 0x3f;
            std::string r;
            if (type == 1)
            {
                r    = "R" + std::to_string(idx);
                maxR = std::max(maxR, idx);
            }
            else if (type == 2)
            {
                r = "v" + std::to_string(inp);
                inputs.insert(inp);
            }
            else if (type == 3)
            {
                if (!slot.count(cst))
                {
                    int n     = (int)slot.size();
                    slot[cst] = n;
                }
                r       = "uVC[" + std::to_string(slot[cst]) + "]";
                auto ov = overrides.find(cst);
                if (ov != overrides.end())
                {
                    std::string e = ov->second;
                    for (size_t at; (at = e.find("$C")) != std::string::npos;)
                        e.replace(at, 2, r);
                    r = "(" + e + ")";
                }
            }
            else
                return "vec4(0.0)";
            r += ".";
            for (int sh : {14, 12, 10, 8})
                r += "xyzw"[(v >> sh) & 3];
            if (abs[k])
                r = "abs(" + r + ")";
            if ((v >> 16) & 1)
                r = "(-" + r + ")";
            return r;
        };

        std::string ve, se;
        if (vop && vmask)
        {
            std::string a = src(0), b = src(1), c = src(2);
            switch (vop)
            {
            case 1:
                ve = a;
                break;
            case 2:
                ve = a + " * " + b;
                break;
            case 3:
                ve = a + " + " + c;
                break;
            case 4:
                ve = a + " * " + b + " + " + c;
                break;
            case 5:
                ve = "vec4(dot(" + a + ".xyz, " + b + ".xyz))";
                break;
            case 6:
                ve = "vec4(dot(vec4(" + a + ".xyz, 1.0), " + b + "))";
                break;
            case 7:
                ve = "vec4(dot(" + a + ", " + b + "))";
                break;
            case 8:
                ve = "vec4(1.0, " + a + ".y * " + b + ".y, " + a + ".z, " + b + ".w)";
                break;
            case 9:
                ve = "min(" + a + ", " + b + ")";
                break;
            case 10:
                ve = "max(" + a + ", " + b + ")";
                break;
            case 11:
                ve = "vec4(lessThan(" + a + ", " + b + "))";
                break;
            case 12:
                ve = "vec4(greaterThanEqual(" + a + ", " + b + "))";
                break;
            case 14:
                ve = "fract(" + a + ")";
                break;
            case 15:
                ve = "floor(" + a + ")";
                break;
            case 16:
                ve = "vec4(equal(" + a + ", " + b + "))";
                break;
            case 17:
                ve = "vec4(0.0)";
                break;
            case 18:
                ve = "vec4(greaterThan(" + a + ", " + b + "))";
                break;
            case 19:
                ve = "vec4(lessThanEqual(" + a + ", " + b + "))";
                break;
            case 20:
                ve = "vec4(notEqual(" + a + ", " + b + "))";
                break;
            case 21:
                ve = "vec4(1.0)";
                break;
            case 22:
                ve = "sign(" + a + ")";
                break;
            default:
                return err = std::string("unsupported RSX vertex opcode ") + VOP[vop], false;
            }
        }
        if (sop && smask)
        {
            std::string c = src(2) + ".x";
            switch (sop)
            {
            case 1:
                se = c;
                break;
            case 2:
                se = "1.0 / " + c;
                break;
            case 4:
                se = "inversesqrt(abs(" + c + "))";
                break;
            case 13:
                se = "log2(" + c + ")";
                break;
            case 14:
                se = "exp2(" + c + ")";
                break;
            case 15:
                se = "sin(" + c + ")";
                break;
            case 16:
                se = "cos(" + c + ")";
                break;
            default:
                return err = "unsupported RSX scalar opcode " + std::to_string(sop), false;
            }
            se = "vec4(" + se + ")";
        }
        if (ve.empty() && se.empty())
        {
            if (end)
                break;
            continue;
        }
        // both halves read before either writes
        if (!ve.empty())
            body += "    tv = " + std::string(sat ? "clamp(" : "(") + ve + (sat ? ", 0.0, 1.0);\n" : ");\n");
        if (!se.empty())
            body += "    ts = " + std::string(sat ? "clamp(" : "(") + se + (sat ? ", 0.0, 1.0);\n" : ");\n");

        auto emit = [&](const std::string &t, int mask, std::vector<std::string> dsts, bool cc)
        {
            for (int i = 0; i < 4; ++i)
            {
                if (!(mask >> i & 1))
                    continue;
                char        ch = "xyzw"[i];
                std::string st;
                for (auto &r : dsts)
                    st += r + "." + ch + " = " + t + "." + ch + "; ";
                if (cc)
                    st += "CC" + std::to_string(ccSel) + "." + ch + " = " + t + "." + ch + "; ";
                if (st.empty())
                    continue;
                if (ctest && cond != 7)
                    st =
                        "if (CC" + std::to_string(ccSel) + "." + "xyzw"[cswz[i]] + " " + TEST[cond] + ") { " + st + "}";
                body += "    " + st + "\n";
            }
        };
        if (!ve.empty())
        {
            std::vector<std::string> dv;
            if (vecResult && dst < 17)
                dv.push_back(OUTN[dst]);
            if (dstTmp != 0x3f)
            {
                dv.push_back("R" + std::to_string(dstTmp));
                maxR = std::max(maxR, dstTmp);
            }
            emit("tv", vmask, dv, cupd);
        }
        if (!se.empty())
        {
            std::vector<std::string> dv;
            if (scaTmp == 0x3f && dst < 17)
                dv.push_back(OUTN[dst]);
            if (scaTmp != 0x3f)
            {
                dv.push_back("R" + std::to_string(scaTmp));
                maxR = std::max(maxR, scaTmp);
            }
            emit("ts", smask, dv, cupd && ve.empty());
        }
        if (end)
            break;
    }

    out.regs.assign(slot.size(), 0);
    out.constants.assign(slot.size() * 4, 0.0f);
    for (auto &kv : slot)
    {
        out.regs[kv.second] = kv.first;
        auto it             = internal.find(kv.first);
        if (it != internal.end())
            for (int k = 0; k < 4; ++k)
                out.constants[kv.second * 4 + k] = it->second[k];
    }

    std::string g = "#version 330 core\n";
    for (int i : inputs)
        g += "layout(location = " + std::to_string(i) + ") in vec4 v" + std::to_string(i) + ";\n";
    g += "uniform vec4 uVC[" + std::to_string(std::max<size_t>(slot.size(), 1)) + "];\n";
    g += rsxVaryings("out");
    g += prelude;
    g += "void main() {\n    vec4 tv, ts, CC0 = vec4(0.0), CC1 = vec4(0.0);\n";
    for (int i = 0; i <= maxR; ++i)
        g += "    vec4 R" + std::to_string(i) + " = vec4(0.0);\n";
    g += "    vec4 oHPOS = vec4(0.0, 0.0, 0.0, 1.0), oCOL0 = vec4(0.0), oCOL1 = vec4(0.0), oBFC0 = vec4(0.0), "
         "oBFC1 = vec4(0.0), oFOG = vec4(0.0), oPSZ = vec4(0.0);\n";
    for (int i = 0; i < 10; ++i)
        g += "    vec4 oTEX" + std::to_string(i) + " = vec4(0.0);\n";
    g += body;
    g += "    gl_Position = oHPOS;\n    vCOL0 = oCOL0; vCOL1 = oCOL1;\n";
    for (int i = 0; i < 10; ++i)
        g += "    vTEX" + std::to_string(i) + " = oTEX" + std::to_string(i) + ";\n";
    g += "}\n";
    out.glsl = g;
    return true;
}
