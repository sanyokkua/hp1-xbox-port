# SPDX-License-Identifier: MIT
"""A skipped indirect call at a site the port verified as "the caller pops the arguments".

recomp_icall_skip_esp decides "the caller cleans up" only from `add esp, N` at the return address; otherwise it puts
esp back before the pushes (as a stdcall callee would have). HP4 GoF's movie player (`sub_001D4D95`, call site
0x1D4DDB, an unresolved timer callback) pops its two args with `pop ecx; pop ecx` three instructions later, so the
rewind left esp 8 bytes high. The calling convention cannot be inferred from the code (after a stdcall callee a
`pop ecx` can restore a saved ecx, `pop; pop` can drop locals), so the port lists each verified call site
(recomp --icall-caller-pop FILE, games/<id>/icall_caller_pop.json via regen.sh), and only there the lift passes
esp + 4 (pop only the return address) as the skip's saved esp. Without a list the lift is unchanged.
"""
import json
import os
import re
import shutil
import subprocess
import tempfile

import hashlib

import pytest

from tools.recomp.__main__ import _load_caller_pop_sites
from tools.recomp.disasm import Instruction, Operand
from tools.recomp.lifter import Lifter
from tools.recomp.test_flag_sse_compare import translate  # noqa: F401 (a fixture)
from tools.recomp.test_icall_guarded_runtime import _inline_function, _macro

GOF = ("52" "ff76f8" "c7460401000000" "ffd1" "8b06" "83660400" "59" "59" "8906" "c3")
SITE = 0x001D4DDB


def _site_saved_esp(code):
    m = re.search(r"RECOMP_ICALL_SAFE_AT\(_icall_target, (.*?), 0x[0-9A-F]+u\)", code)
    assert m, code
    return m.group(1)


def _lift_call(listed):
    lifter = Lifter()
    lifter.icall_caller_pop_sites = frozenset(listed)
    insn = Instruction(SITE, 2, "call", "ecx", "ffd1")
    insn.operands = [Operand(type="reg", reg="ecx")]
    return "\n".join(lifter.lift_instruction(insn))


def test_listed_site_pops_only_the_return_address():
    assert _site_saved_esp(_lift_call({SITE})) == "(esp + 4u) /* the caller pops the arguments */"


def test_unlisted_site_keeps_the_rewind():
    assert _site_saved_esp(_lift_call(set())) == "_icall_esp"
    assert _site_saved_esp(_lift_call({SITE + 2})) == "_icall_esp"     # the return address is not the site


def test_nothing_is_inferred_from_the_code(translate):  # noqa: F811
    # The GoF shape, a deferred add esp, and the ambiguous `push; call; pop ecx; ret`: all unlisted, all unchanged.
    for code in (GOF, "52" "52" "ffd1" "8b06" "83c408" "c3", "51" "ffd1" "59" "c3"):
        assert _site_saved_esp(translate(code)) == "_icall_esp"


def _pop_file(d, body):
    path = os.path.join(d, "icall_caller_pop.json")
    with open(path, "w") as f:
        json.dump(body, f)
    return path


def _xbe(d, data=b"XBEH fake image"):
    path = os.path.join(d, "default.xbe")
    with open(path, "wb") as f:
        f.write(data)
    return path, hashlib.sha1(data).hexdigest()


def test_site_list_carries_the_xbe_it_was_verified_against():
    # Each site was checked by hand against one binary; the file names it by SHA-1, so another build of the game
    # (other addresses) cannot pick the list up.
    with tempfile.TemporaryDirectory() as d:
        xbe, sha1 = _xbe(d)
        path = _pop_file(d, {"xbe_sha1": sha1, "sites": [
            {"address": "0x001D4DDB", "note": "movie player timer; pop ecx; pop ecx"}, "0x00010000"]})
        assert _load_caller_pop_sites(path, xbe) == {0x001D4DDB, 0x00010000}
        assert _load_caller_pop_sites(None, xbe) == set()


def test_site_list_for_another_xbe_is_refused():
    with tempfile.TemporaryDirectory() as d:
        xbe, _sha1 = _xbe(d)
        path = _pop_file(d, {"xbe_sha1": "0" * 40, "sites": ["0x001D4DDB"]})
        with pytest.raises(SystemExit) as e:
            _load_caller_pop_sites(path, xbe)
        assert "xbe_sha1" in str(e.value)


def test_site_list_without_a_digest_is_refused():
    with tempfile.TemporaryDirectory() as d:
        xbe, _sha1 = _xbe(d)
        with pytest.raises(SystemExit) as e:
            _load_caller_pop_sites(_pop_file(d, ["0x001D4DDB"]), xbe)
        assert "xbe_sha1" in str(e.value)


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
typedef void (*recomp_func_t)(void);
#define ICALL_TRACE_SIZE 16
volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_trace_idx;
volatile uint64_t g_icall_count;
uint32_t g_xbox_code_lo = 0x00010000u, g_xbox_code_hi = 0x00020000u;
uint32_t g_esp, eax;
#define esp g_esp
#define RECOMP_ICALL_OBSERVE(va, flags) ((void)0)
#define RECOMP_ICALL_OBSERVE_SITE(site, va) ((void)0)
#define RECOMP_ABI_CALL(va, fn) (fn)()
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return 0; }
recomp_func_t recomp_lookup(uint32_t va) { (void)va; return 0; }
recomp_func_t recomp_lookup_kernel(uint32_t va) { (void)va; return 0; }
void recomp_icall_fail_log(uint32_t va) { (void)va; }
void recomp_icall_not_code_log(uint32_t va) { (void)va; }
static uint8_t g_mem[0x2000];
#define MEM8(a)  (*(uint8_t *)(g_mem + (a)))
#define MEM32(a) (*(uint32_t *)(g_mem + (a)))
#define RECOMP_ICALL_FAIL_SYNC() ((void)0)
@SKIP_ESP@
@IS_CODE@
@SAFE_AT@
int main(void) {
    uint32_t _icall_target = 0x00011300u;     /* unresolved */
    g_esp = 0x1000u;
    { uint32_t _icall_esp = g_esp;
      g_esp -= 8;                             /* two args */
      g_esp -= 4; MEM32(g_esp) = 0x0001000Du; /* return address: the mov after the call, not an add esp */
      RECOMP_ICALL_SAFE_AT(_icall_target, @SAVED@, 0x0001000Bu); }
    g_esp += 8;                               /* pop ecx; pop ecx */
    printf("%X\n", g_esp);
    return 0;
}
"""


def test_skipped_call_then_caller_pops_leaves_esp_where_it_started():
    cc = shutil.which("clang") or shutil.which("cc")
    if not cc:
        return
    saved = _site_saved_esp(_lift_call({SITE}))
    src = (HARNESS.replace("@IS_CODE@", _macro("RECOMP_ICALL_IS_CODE"))
           .replace("@SAFE_AT@", _macro("RECOMP_ICALL_SAFE_AT"))
           .replace("@SKIP_ESP@", _inline_function("recomp_icall_skip_esp"))
           .replace("@SAVED@", saved))
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write(src)
        r = subprocess.run([cc, "-w", c_path, "-o", exe], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-2000:]
        out = subprocess.run([exe], check=True, capture_output=True, text=True).stdout.strip()
    assert out == "1000", out


def test_recomp_and_regen_take_the_list():
    import sys
    root = os.path.join(os.path.dirname(__file__), "..", "..")
    r = subprocess.run([sys.executable, "-m", "tools.recomp", "--help"], cwd=root, capture_output=True, text=True)
    assert "--icall-caller-pop" in r.stdout, r.stdout + r.stderr
    regen = open(os.path.join(root, "..", "tools", "regen.sh"), encoding="utf-8").read()
    assert 'icall_caller_pop.json' in regen and "--icall-caller-pop" in regen
