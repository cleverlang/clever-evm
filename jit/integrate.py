#!/usr/bin/env python3
"""Add a dispatch at the generated evmResume loop head.

The runner's initialization, instruction bodies and result epilogue are used
verbatim. A native side exit resumes at that PC in the same loop iteration.
Match the pinned generator's structure and fail closed if it changes.
"""
import pathlib
import re
import sys

# A function of module `vm` of package `evm` is `evm___vm__name` in the C (`evm__name` in the
# root module): match either.
M = r"evm__(?:_[a-z0-9_]+?__)?"

HELPERS = ("jRevert", "memExpand", "copyPadded", "keccak256Of", "tFind",
           "sstoreCost", "div256", "sdiv256", "mod256", "smod256", "addmod256",
           "mulmod256Cached")
X86_HELPERS = ("signextend256", "sar256")


def unique(pattern, text):
    matches = list(re.finditer(pattern, text, re.MULTILINE))
    if len(matches) != 1:
        raise SystemExit(f"evmResume integration expected one match for {pattern!r}, found {len(matches)}")
    return matches[0]


def integrate_top_call(source):
    signature = unique(r"^uint64_t clv_f\d+_" + M + r"runTopCall\((.*)\) \{$", source)
    args = dict((name, var) for var, name in re.findall(r"\b(v\d+_(\w+))\b", signature[1]))
    enter = """
#ifdef CLEVER_EVM_JIT
  CleverJitFrame jit_frame;
  uint8_t jit_context[16 * 8] = {{0}};
  uint8_t jit_modulus[10 * 8];
  const CleverJitProgram *jit_top = NULL;
  if ({fs_len} >= 48 && {res_len} >= 16 && {env_len} >= 52 && {inputLen} <= {inb_len}) {{
    jit_top = jit_top_program(&jit_frame, {codeId}, {ct}, {ct_len}, {ca}, {ca_len}, {ja}, {ja_len});
    if (jit_top) {{
      __builtin_memcpy({env}, {addr}, 32);
      __builtin_memcpy({env} + 32, {caller}, 32);
      __builtin_memcpy({env} + 64, {value}, 32);
      const uint8_t *code = jit_frame.code;
      uint64_t code_len = jit_frame.code_len;
      jit_frame = (CleverJitFrame) {{
        .stack = {stk}, .memory = {mem}, .input = {inb}, .env = {env}, .input_len = {inputLen},
        .gas = {gas}, .helper = jit_helper_address(), .code = code, .code_len = code_len,
        .memory_len = {mem_len}, .storage = {st}, .storage_len = {st_len},
        .journal = {jr}, .journal_len = {jr_len}, .context = jit_context, .modulus_cache = jit_modulus,
        .logs = {logs}, .log_cap = {logs_len} / 24, .ldata = {ldata}, .ldata_len = {ldata_len},
        .self_acct = {self}, .keccak_fast = jit_keccak_fast_address()
      }};
      clv_st64(jit_context + 88, {self});
      if (jit_top->features & JIT_STORAGE) jit_start_storage(&jit_frame);
      if (jit_top->features & JIT_MULMOD) __builtin_memset(jit_modulus, 0, sizeof jit_modulus);
      clever_jit_run_entry(jit_top, &jit_frame, jit_top->entries[0]);
      if (jit_frame.halt) return jit_top_result(&jit_frame, {res}, {rd}, {rd_len},
                                              {at}, {at_len}, {tt}, {tt_len}, {mark});
    }}
  }}
#endif
""".format(**args)
    end = source.index("\n/* Flow function ", signature.end())
    body = source[signature.end():end]
    resume = unique(r"^  v\d+_call = clv_f\d+_" + M + r"runMessage\(", body)
    hook = """#ifdef CLEVER_EVM_JIT
  if (jit_top) jit_top_continue(&jit_frame, {fs}, {res});
#endif
""".format(**args)
    return source[:signature.end()] + enter + body[:resume.start()] + hook + body[resume.start():] + source[end:]


def integrate(source):
    aliases = "".join(
        f"#define jit_{name} {unique(r'^.*\b(clv_f\d+_' + M + name + r')\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
        for name in HELPERS
    )
    aliases += "#if defined(__x86_64__)\n" + "".join(
        f"#define jit_{name} {unique(r'^.*\b(clv_f\d+_' + M + name + r')\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
        for name in X86_HELPERS
    ) + "#endif\n"
    aliases += f"#define jit_keccakP1600 {unique(r'^.*\b(clv_f\d+_keccakP1600)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    aliases += f"#define jit_keccak256_32 {unique(r'^.*\b(clv_f\d+_keccak256_32)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    aliases += f"#define jit_keccak256_64 {unique(r'^.*\b(clv_f\d+_keccak256_64)\(.* __attribute__\(\(unused\)\);$', source)[1]}\n"
    resume = unique(r"^/\* Flow function " + M + r"evmResume \*/\n", source)
    start = resume.end()
    end = source.index("\n/* Flow function ", start)
    body = source[start:end]
    signature = unique(r"^uint64_t (clv_f\d+_" + M + r"evmResume)\(.*(?=\) \{$)", body)
    res = unique(r"^.*\bv8_stk, .*\bv9_mem, .*\bv10_mem_len, .*\b(v\d+_res), .*\bv\d+_res_len\)", body)[1]
    table = unique(r"^  v\d+_" + M + r"OPTAB = \(uint8_t \*\)(clv_d\d+_" + M + r"OPTAB);$", body)[1]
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
      ? clever_jit_prepare(v0_cpad, v1_cpad_len, v2_jd, v3_jd_len, {table}, jit_hash_identity) : NULL;
  CleverJitFrame jit_frame = {{
    .stack = v8_stk, .memory = v9_mem, .input = v4_input,
    .env = v6_env, .input_len = v5_input_len, .memory_len = v10_mem_len,
    .helper = jit_helper_address(), .code = v0_cpad, .code_len = v1_cpad_len - 33,
    .storage = v11_st, .storage_len = v12_st_len,
    .journal = v21_jr, .journal_len = v22_jr_len,
    .context = {context}, .modulus_cache = {cache},
    .logs = v15_logs, .log_cap = v16_logs_len / 24,
    .ldata = v17_ldata, .ldata_len = v18_ldata_len,
    .self_acct = clv_ld64({context} + 11 * 8),
    .is_static = clv_ld64({context} + 13 * 8),
    .keccak_fast = jit_keccak_fast_address()
  }};
  if (jit_program && (jit_program->features & JIT_STORAGE)) jit_start_storage(&jit_frame);
#endif
"""
    hook = f"""#ifdef CLEVER_EVM_JIT
      if (jit_program) {{
        jit_frame.pc = {pc};
        jit_frame.sp = {sp};
        jit_frame.gas = {gas};
        jit_frame.msize = {msize};
        clever_jit_run(jit_program, &jit_frame);
        if (jit_frame.halt) return jit_publish(&jit_frame, {res});
        {pc} = jit_frame.pc;
        {sp} = jit_frame.sp;
        {gas} = jit_frame.gas;
        {msize} = jit_frame.msize;
      }}
#endif
"""
    # Bypass Tier-1 schedule diversion so hot frames reach the native backend.
    out_src = (
        '#ifdef CLEVER_EVM_JIT\n#include "jit_internal.h"\n#endif\n'
        + source[:resume.start()]
        + '#ifdef CLEVER_EVM_JIT\n' + aliases + '#include "runtime.inc"\n#endif\n'
        + resume[0] + body[:signature.end()] + ", const uint8_t *jit_hash_identity"
        + body[signature.end():before.start()] + frame
        + body[before.start():loop.start()] + hook + body[loop.start():loop.end()]
        + f"#ifdef CLEVER_JIT_PROFILE\n"
          f"      clever_jit_profile({loop[3]}, {sp}, v8_stk);\n#endif\n"
        + body[loop.end():] + source[end:]
    )
    name = signature[1]
    prototype = unique(rf"^static uint64_t {name}\(.*(?=\) __attribute__)", out_src)
    out_src = out_src[:prototype.end()] + ", const uint8_t *" + out_src[prototype.end():]
    bare_call = unique(rf"^  v\d+_call = {name}\(.*(?=\);$)", out_src)
    out_src = out_src[:bare_call.end()] + ", NULL" + out_src[bare_call.end():]
    world_call = unique(
        rf"^ +v\d+_call = {name}\(.*(?=\);\n(?:.+\n){{1,6}}"
        r" +v\d+_call = clv_f\d+_" + M + r"tierCompile\((v\d+_ct), (v\d+_ct_len), "
        r"v\d+_ca, v\d+_ca_len, v\d+_ja, v\d+_ja_len, (v\d+_call)\);)",
        out_src,
    )
    binding = f", jit_code_identity({world_call[1]}, {world_call[2]}, {world_call[3]})"
    out_src = out_src[:world_call.end()] + binding + out_src[world_call.end():]
    out_src, hooked = re.subn(
        r"^(uint64_t clv_f\d+_" + M + r"tierCompile\(.*\) \{\n)",
        r"\1#ifdef CLEVER_EVM_JIT\n  return 0;\n#endif\n",
        out_src,
        count=1,
        flags=re.MULTILINE,
    )
    if hooked != 1:
        raise SystemExit("evmResume integration expected one definition of tierCompile")
    out_src, hooked = re.subn(
        r"^(uint64_t clv_f\d+_" + M + r"evmRunT1\(.*\) \{\n)",
        r"\1#ifdef CLEVER_EVM_JIT\n  return 81;\n#endif\n",
        out_src,
        count=1,
        flags=re.MULTILINE,
    )
    if hooked != 1:
        raise SystemExit("evmResume integration expected one definition of evmRunT1")
    return integrate_top_call(out_src)


if __name__ == "__main__":
    original, output = (pathlib.Path(arg) for arg in sys.argv[1:])
    output.write_text(integrate(original.read_text()))
