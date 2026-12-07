#!/usr/bin/env python3
# DESCRIPTION: Verilator: Verilog Test driver/expect definition
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of either the GNU Lesser General Public License Version 3
# or the Perl Artistic License Version 2.0.
# SPDX-License-Identifier: LGPL-3.0-only OR Artistic-2.0

# Resiliator names each flip-flop after the signal written by the module that
# writes it, not after an output port that merely connects to it.

import vltest_bootstrap

test.scenarios('vlt')

test.compile(verilator_flags2=["--resiliator t"], verilator_make_gmake=False)

names = re.findall(r'R"\((.*?)\)"',
                   test.file_contents(test.obj_dir + "/resiliator_flop_names.cpp"))


def bits(name, idxs):
    return [name + "[" + str(i) + "]" for i in idxs]


expected = (bits("t.own_q", range(4)) + bits("t.u_drv.q", range(4)) +
            bits("t.pass_q", range(4)) + bits("t.u_wrap.u_reg.q", range(4)) +
            bits("t.u_shared.q", range(4)) + bits("t.u_half.tap", range(2)) +
            bits("t.half_q", range(2, 4)) + bits("t.dead_q", range(4)))

if sorted(names) != sorted(expected):
    test.error("Flip-flop names differ:\n  got:      " + " ".join(sorted(names)) +
               "\n  expected: " + " ".join(sorted(expected)))

test.passes()
