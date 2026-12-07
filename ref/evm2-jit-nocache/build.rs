// Exports evm2-jit-builtins' `__revmc_builtin_*` symbols, which JIT-compiled code calls.
fn main() {
    evm2_jit_build::emit();
}
