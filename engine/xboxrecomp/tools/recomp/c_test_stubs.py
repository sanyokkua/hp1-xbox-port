"""C stand-ins for the runtime hooks every lifted function now calls, for tests that compile lifted code with their
own small prelude instead of templates/runtime/recomp_types.h.

A lifted function keeps the guest registers in locals (`uint32_t g_eax = recomp_leaf_ld_eax();` on entry,
`recomp_leaf_st_eax(g_eax);` before each return) and starts with RECOMP_PREEMPT(). In these tests the registers are
the test's own file-scope variables, which the lifted body reads and writes by name: loading returns that variable,
storing does nothing (the body already wrote it), and the preemption point is empty.
"""

_REGS = ("eax", "ecx", "edx", "ebx", "esi", "edi", "ebp", "esp")

LEAF_STUBS = "\n".join(
    ["#define RECOMP_PREEMPT() ((void)0)"]
    + [f"#define recomp_leaf_ld_{r}() ({r})" for r in _REGS]
    + [f"#define recomp_leaf_st_{r}(v) ((void)(v))" for r in _REGS]
) + "\n"


def strip_leaf_sync(code):
    """Lifted C without the register load/store pairs around calls and returns, for tests that look for the shape of
    a call or return: `{ recomp_leaf_st_eax(g_eax); return; }` reads as `return;` again."""
    import re
    code = re.sub(r"recomp_leaf_st_\w+\(g_\w+\); ?", "", code)
    code = re.sub(r"g_\w+ = recomp_leaf_ld_\w+\(\); ?", "", code)
    code = re.sub(r"recomp_fp_top_st\(g_fp_top\); ?", "", code)
    code = re.sub(r"g_fp_top = recomp_fp_top_ld\(\); ?", "", code)
    return re.sub(r"\{ ?(\{ ?)?return; ?(\} ?)?\}", "return;", code)
