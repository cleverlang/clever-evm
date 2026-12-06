#!/usr/bin/env python3
"""Add a dispatch at the generated evmResume loop head.

The runner's initialization, instruction bodies and result epilogue are used
verbatim. A native side exit resumes at that PC in the same loop iteration.
Match the pinned generator's structure and fail closed if it changes.
"""
import pathlib
import re
import sys

HELPERS = ("memExpand", "copyPadded", "keccak256Of", "tFind",
           "sstoreCost", "div256", "sdiv256", "mod256", "smod256", "addmod256",
           "mulmod256Cached")


def unique(pattern, text):
    matches = list(re.finditer(pattern, text, re.MULTILINE))
    if len(matches) != 1:
        raise SystemExit(f"evmResume integration expected one match for {pattern!r}, found {len(matches)}")
    return matches[0]


def integrate(source):
    aliases = "".join(
        f"#define jit_{name} {unique(r'^.*\b(clv_f\d+_evm__' + name + r')\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
        for name in HELPERS
    )
    aliases += f"#define jit_keccakP1600 {unique(r'^.*\b(clv_f\d+_keccakP1600)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    aliases += f"#define jit_keccak256_32 {unique(r'^.*\b(clv_f\d+_keccak256_32)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    aliases += f"#define jit_keccak256_64 {unique(r'^.*\b(clv_f\d+_keccak256_64)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    resume = unique(r"^/\* Flow function evm__evmResume \*/\n", source)
    start = resume.end()
    end = source.index("\n/* Flow function ", start)
    body = source[start:end]
    unique(r"^uint64_t clv_f\d+_evm__evmResume\(.*\) \{$", body)
    unique(r"^.*\bv8_stk, .*\bv9_mem, .*\bv10_mem_len, .*\bv\d+_res, .*\bv\d+_res_len\)", body)
    table = unique(r"^  v\d+_evm__OPTAB = \(uint8_t \*\)(clv_d\d+_evm__OPTAB);$", body)[1]
    loop = unique(
        r"^      (v\d+_t) = (v\d+_pc) >= v\d+_t;\n"
        r"      if \(\1\) \{\n(?:        .*\n)+?      \}\n"
        r"      v\d+_snap = \2;\n"
        r"      (v\d+_ld) = clv_ld8\(\(\(uint8_t \*\)v0_cpad\).*\n",
        body,
    )
    pc = loop[2]
    sp = unique(r"^    (v\d+_sp) = UINT64_C\(1024\);$", body)[1]
    gas = unique(r"^  (v\d+_gas) = v\d+_ld;$", body)[1]
    msize = unique(r"^  (v\d+_msize) = v\d+_ld;$", body)[1]
    context = unique(r"^  uint8_t \*(v\d+_cs) = 0;$", body)[1]
    cache = unique(r"^  uint8_t \*(v\d+_mm) = 0;$", body)[1]
    before = unique(r"^  \{ /\* block for_end0 \*/\n    L\d+_for1:; /\* loop for1 \*/", body)
    frame = f"""#ifdef CLEVER_EVM_JIT
  const CleverJitProgram *jit_program = v7_env_len >= 52 && {msize} <= v10_mem_len && !({msize} & 31)
      ? clever_jit_prepare(v0_cpad, v1_cpad_len, v2_jd, v3_jd_len, {table}) : NULL;
  uint64_t jit_st_cap = (v12_st_len >= 24) ? clv_ld64(v11_st) : 0;
  uint64_t jit_st_mask = (jit_st_cap && !(jit_st_cap & (jit_st_cap - 1)) && jit_st_cap <= ((v12_st_len - 8) >> 4)) ? (jit_st_cap - 1) : 0;
  CleverJitFrame jit_frame = {{
    .stack = v8_stk, .memory = v9_mem, .input = v4_input,
    .env = v6_env, .input_len = v5_input_len, .memory_len = v10_mem_len,
    .helper = jit_helper_address(), .code = v0_cpad, .code_len = v1_cpad_len - 33,
    .storage = v11_st, .storage_len = v12_st_len,
    .journal = v21_jr, .journal_len = v22_jr_len,
    .context = {context}, .modulus_cache = {cache},
    .logs = v15_logs, .logs_len = v16_logs_len,
    .ldata = v17_ldata, .ldata_len = v18_ldata_len,
    .storage_mask = jit_st_mask,
    .journal_cap = (v22_jr_len > 0) ? ((v22_jr_len - 1) / 3) : 0,
    .hot_slots = jit_hot_table,
    .hot_epoch = ++jit_frame_epoch,
    .self_acct = clv_ld64({context} + 11 * 8),
    .is_static = clv_ld64({context} + 13 * 8),
    .keccak_fast = jit_keccak_fast_address()
  }};
#endif
"""
    hook = f"""#ifdef CLEVER_EVM_JIT
      if (jit_program) {{
        jit_frame.pc = {pc};
        jit_frame.sp = {sp};
        jit_frame.gas = {gas};
        jit_frame.msize = {msize};
        clever_jit_run(jit_program, &jit_frame);
        {pc} = jit_frame.pc;
        {sp} = jit_frame.sp;
        {gas} = jit_frame.gas;
        {msize} = jit_frame.msize;
      }}
#endif
"""
    # When CLEVER_EVM_JIT is enabled, bypass Tier-1 schedule diversion in tierEnter/tierCold so hot frames enter evmResume -> ARM64 JIT.
    out_src = (
        '#ifdef CLEVER_EVM_JIT\n#include "arm64_jit.h"\n#endif\n'
        + source[:resume.start()]
        + '#ifdef CLEVER_EVM_JIT\n' + aliases + '#include "runtime.inc"\n#endif\n'
        + resume[0] + body[:before.start()] + frame
        + body[before.start():loop.start()] + hook + body[loop.start():loop.end()]
        + f"#ifdef CLEVER_JIT_PROFILE\n"
          f"      clever_jit_profile({loop[3]}, {sp}, v8_stk);\n#endif\n"
        + body[loop.end():] + source[end:]
    )
    rm_call = unique(
        r"( +)(v\d+_call = clv_f\d+_evm__evmResume\(.*\n"
        r"(?:.+\n){1,6}"
        r" +v\d+_call = clv_f\d+_evm__tierCompile\((v\d+_ct, v\d+_ct_len, v\d+_ca, v\d+_ca_len, v\d+_ja, v\d+_ja_len, v\d+_call)\);)",
        out_src,
    )
    out_src = (
        out_src[:rm_call.start()]
        + f"#ifdef CLEVER_EVM_JIT\n{rm_call[1]}clever_jit_hint_code({rm_call[3]});\n#endif\n"
        + rm_call[1] + rm_call[2]
        + out_src[rm_call.end():]
    )
    out_src = re.sub(
        r"^(uint64_t clv_f\d+_evm__tierCompile\(.*\) \{\n)",
        r"\1#ifdef CLEVER_EVM_JIT\n  return 0;\n#endif\n",
        out_src,
        count=1,
        flags=re.MULTILINE,
    )
    out_src = re.sub(
        r"^(uint64_t clv_f\d+_evm__evmRunT1\(.*\) \{\n)",
        r"\1#ifdef CLEVER_EVM_JIT\n  return 81;\n#endif\n",
        out_src,
        count=1,
        flags=re.MULTILINE,
    )
    return out_src


if __name__ == "__main__":
    original, output = (pathlib.Path(arg) for arg in sys.argv[1:])
    output.write_text(integrate(original.read_text()))
