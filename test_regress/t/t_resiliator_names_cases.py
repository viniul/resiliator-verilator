#!/usr/bin/env python3
# DESCRIPTION: Verilator: Verilog Test driver/expect definition
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of either the GNU Lesser General Public License Version 3
# or the Perl Artistic License Version 2.0.
# SPDX-License-Identifier: LGPL-3.0-only OR Artistic-2.0

# Resiliator flip-flop names for writes to unpacked elements and members, writes
# at a run-time index, hierarchical writes, task ref arguments, escaped
# identifiers and struct members, split variables, top-level ports of one or more
# top modules, selection by the name in the table, and merged registers. Each design
# is compiled on its own; its names must equal the expected ones.

import vltest_bootstrap

test.scenarios('vlt')

DESIGNS = {
    "array": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [3:0] q[0:1]);
  always_ff @(posedge clk) q[0] <= q[0]+d[3:0];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [3:0] p[0:1];
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p[1] <= p[1]-d[7:4];
  
  assign obs = {p[0],p[1]};
endmodule
""",
    "array_bits": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [3:0] q[0:1]);
  always_ff @(posedge clk) q[0][1:0] <= q[0][1:0]+d[3:2];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [3:0] p[0:1];
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) begin p[0][3:2] <= p[0][3:2]^d[7:6]; p[1] <= p[1]-d[7:4]; end
  
  assign obs = {p[0],p[1]};
endmodule
""",
    "struct": r"""
typedef struct { logic [3:0] a; logic [3:0] b; } pair_t;
module leaf(input logic clk,input logic [7:0] d,output pair_t q);
  always_ff @(posedge clk) q.a <= q.a+d[3:0];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  pair_t p;
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p.b <= p.b-d[7:4];
  
  assign obs = {p.a,p.b};
endmodule
""",
    "sparse": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  always_ff @(posedge clk) q[{d[1:0],1'b0}] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  for (genvar i=1;i<8;i+=2) always_ff @(posedge clk) p[i] <= d[i] ^ p[i];
  
  assign obs = p;
endmodule
""",
    "signed": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  always_ff @(posedge clk) q[3 + $signed(d[1:0])] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  
  assign obs = p;
endmodule
""",
    "wideindex": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  always_ff @(posedge clk) q[{64'b0,d[1:0]} + 66'd2] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  
  assign obs = p;
endmodule
""",
    "target": r"""
module leaf(input logic clk,input logic [3:0] d,output logic [3:0] o);
  logic [3:0] reg_q;
  always_ff @(posedge clk) reg_q <= d;
  assign o = reg_q;
endmodule
module t(input logic clk,input logic [3:0] d,output logic [7:0] o);
  leaf x(.clk,.d,.o(o[3:0]));
  leaf y(.clk,.d,.o(o[7:4]));
endmodule
""",
    "hier_internal": r"""
module child(output logic [3:0] q);
endmodule
module t(input logic clk,input logic [3:0] d,output logic [3:0] o);
  logic [3:0] p;
  child u(.q(p));
  always_ff @(posedge clk) u.q <= u.q+d;
  assign o = p ^ d;
endmodule
""",
    "escaped": r"""
module child(input logic clk,input logic [3:0] d,output logic [3:0] q);
  always_ff @(posedge clk) q <= q+d;
endmodule
module t(input logic clk,input logic [3:0] d,output logic [7:0] o);
  logic [3:0] \u.q ;
  logic [3:0] p;
  child u(.clk,.d,.q(p));
  always_ff @(posedge clk) \u.q  <= \u.q  - d;
  assign o = {p,\u.q } ^ {d,d};
endmodule
""",
    "split": r"""
module t(input logic clk,input logic [7:0] d,output logic [7:0] o);
  logic [7:0] q /*verilator split_var*/;
  always_ff @(posedge clk) q[3:0] <= q[3:0]+d[3:0];
  always_ff @(posedge clk) q[7:4] <= q[7:4]-d[7:4];
  assign o = q ^ d;
endmodule
""",
    "split2": r"""
module t(input logic clk,input logic [7:0] d,output logic [7:0] o);
  logic [1:0][3:0] q /*verilator split_var*/;
  always_ff @(posedge clk) q[0] <= q[0]+d[3:0];
  always_ff @(posedge clk) q[1] <= q[1]-d[7:4];
  assign o = q ^ d;
endmodule
""",
    "top_output": r"""
module t(input logic clk, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) q <= q + d;
endmodule
""",
    "task_ref_auto": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  task automatic save(ref logic [7:0] a); a <= a+d; endtask
 always_ff @(posedge clk) save(q);
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  
  
  assign obs = p;
endmodule
""",
    "task": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  task automatic save(); q <= q+d; endtask
  always_ff @(posedge clk) save();
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  
  
  assign obs = p;
endmodule
""",
    "gen_port": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  for(genvar j=0;j<4;j++) begin : g always_ff @(posedge clk) q[2*j] <= d[j]; end
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  for(genvar i=1;i<8;i+=2) always_ff @(posedge clk) p[i] <= d[i];
  
  assign obs = p;
endmodule
""",
    "packed_fields": r"""
typedef struct packed {logic[3:0] a; logic[3:0] b;} pair_t;
module leaf(input logic clk,input logic [7:0] d,output pair_t q);
  always_ff @(posedge clk) q.a <= q.a+d[3:0];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] o);
  pair_t p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p.b <= p.b-d[3:0];
  assign o=p+d;
endmodule
""",
    "wrap": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [7:0] q);
  always_ff @(posedge clk) q[3'(d[2:0]+3'd5)] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [7:0] p;
  leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  
  assign obs = p;
endmodule
""",
    "dtype": r"""
module leaf(input logic clk,input logic [7:0] d,output logic [11:4] q);
  always_ff @(posedge clk) q <= q + d;
endmodule
module t(input logic clk,input logic [7:0] d,output logic [15:0] obs);
  logic [0:7] p;
  leaf u(.clk,.d,.q(p));
  
  
  assign obs = p;
endmodule
""",
    "sub64": r"""
module leaf(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q[(64'(d[0]) - 64'd1) >> 63] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] obs);
  logic [7:0] p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  assign obs=p^d;
endmodule""",
    "mul64": r"""
module leaf(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q[((64'(d[0]) - 64'd1) * 64'd3) >> 62] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] obs);
  logic [7:0] p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  assign obs=p^d;
endmodule""",
    "xor": r"""
module leaf(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q[({d[1:0],1'b0} ^ 3'd1)] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] obs);
  logic [7:0] p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  assign obs=p^d;
endmodule""",
    "concat64": r"""
module leaf(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q[({d[0],64'b0} >> 64)] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] obs);
  logic [7:0] p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  assign obs=p^d;
endmodule""",
    "high_sel": r"""
module leaf(input logic clk, input logic [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q[({d[1:0],80'b0} >> 80)] <= d[7];
endmodule
module t(input logic clk,input logic [7:0] d,output logic [7:0] obs);
  logic [7:0] p; leaf u(.clk,.d,.q(p));
  always_ff @(posedge clk) p <= p+d;
  assign obs=p^d;
endmodule""",
    "tops": r"""
module alpha(input logic ca, input logic da, output logic ra);
  always_ff @(posedge ca) ra <= da ^ ra;
endmodule
module beta(input logic cb,input logic db,output logic rb);
  always_ff @(posedge cb) rb <= db ^ rb;
endmodule""",
    "child": r"""
module leaf(input logic clk,input logic [3:0] d,output logic [3:0] q);
 always_ff @(posedge clk) q <= q+d;
endmodule
module t(input logic clk,input logic [3:0] d,output logic [3:0] o);
 logic [3:0] p; leaf u(.clk,.d,.q(p)); assign o=p^d;
endmodule""",
    "escaped_reg": r"""
module t(input logic clk,input logic [3:0] d, output logic [3:0] o);
  logic [3:0] \a[3] ;
  always_ff @(posedge clk) \a[3]  <= \a[3]  + d;
  assign o = \a[3]  ^ d;
endmodule""",
    "split_unpacked": r"""
module t(input logic clk,input logic [7:0] d,output logic [7:0] o);
 logic [3:0] r[4:3] /*verilator split_var*/;
 always_ff @(posedge clk) r[3] <= r[3] + d[3:0];
 always_ff @(posedge clk) r[4] <= r[4] - d[7:4];
 assign o={r[4],r[3]} ^ d;
endmodule""",
    "member": r"""
typedef struct packed { logic [2:0] \a.b ; logic s; } ppay;
typedef struct { logic [2:0] \a.b ; logic s; } upay;
module t(input logic clk,input logic [3:0] d, output logic [7:0] o);
  ppay r;
  upay v;
  always_ff @(posedge clk) begin r.\a.b  <= r.\a.b  + d[2:0]; r.s <= r.s ^ d[3]; end
  always_ff @(posedge clk) begin v.\a.b  <= v.\a.b  - d[2:0]; v.s <= v.s ^ d[0]; end
  assign o = {r.\a.b ,r.s,v.\a.b ,v.s} ^ {d,d};
endmodule""",
}


def bits(path, idxs):
    return [path + "[" + str(i) + "]" for i in idxs]


def merged(first, second):
    return [a + " = " + b for a, b in zip(first, second)]


def dynamic(reachable):
    # Child writes t.p[i] at a run-time index i; the parent writes all of t.p
    return [("t.p[%d] = t.u.q[%d]" % (i, i)) if i in reachable else "t.p[%d]" % i
            for i in range(8)]


both = merged(bits("t.x.reg_q", range(4)), bits("t.y.reg_q", range(4)))
CASES = [
    ("array", "t", [], bits("t.u.q[0]", range(4)) + bits("t.p[1]", range(4))),
    ("array_bits", "t", [],
     bits("t.u.q[0]", range(2)) + bits("t.p[0]", range(2, 4)) + bits("t.p[1]", range(4))),
    ("struct", "t", [], bits("t.u.q.a", range(4)) + bits("t.p.b", range(4))),
    ("sparse", "t", [], bits("t.u.q", range(0, 8, 2)) + bits("t.p", range(1, 8, 2))),
    ("signed", "t", [], dynamic(range(1, 5))),
    ("wideindex", "t", [], dynamic(range(2, 6))),
    ("wrap", "t", [], dynamic(range(8))),
    ("target", "t", [], both),
    ("target", "t.x", [], both),
    ("target", "t.x", ["-fno-dedup"], bits("t.x.reg_q", range(4))),
    ("hier_internal", "t", [], bits("t.u.q", range(4))),
    ("escaped", "t", [], bits("t.\\u.q ", range(4)) + bits("t.u.q", range(4))),
    ("split", "t", [], bits("t.q", range(8))),
    ("split2", "t", [], bits("t.q[0]", range(4)) + bits("t.q[1]", range(4))),
    ("top_output", "t", [], bits("t.q", range(4))),
    ("task_ref_auto", "t", [], bits("t.u.q", range(8))),
    ("task", "t", [], bits("t.u.q", range(8))),
    ("gen_port", "t", [], bits("t.u.q", range(0, 8, 2)) + bits("t.p", range(1, 8, 2))),
    ("packed_fields", "t", [], bits("t.p.b", range(4)) + bits("t.u.q.a", range(4))),
    ("dtype", "t", [], bits("t.u.q", range(4, 12))),
    # 64-bit arithmetic wraps, and ends up in range again
    ("sub64", "t", [], dynamic([0, 1])),
    ("mul64", "t", [], dynamic([0, 3])),
    ("xor", "t", [], dynamic([1, 3, 5, 7])),
    ("concat64", "t", [], dynamic([0, 1])),
    ("high_sel", "t", [], dynamic(range(4))),
    # Two top modules, no --top-module
    ("tops", "alpha", [], ["alpha.ra"]),
    ("tops", "beta", [], ["beta.rb"]),
    # Selected by the name in the table, not the parent net it is stored in
    ("child", "t.u", [], bits("t.u.q", range(4))),
    ("escaped_reg", "t.\\a[3] ", [], bits("t.\\a[3] ", range(4))),
    ("split_unpacked", "t", [], bits("t.r[3]", range(4)) + bits("t.r[4]", range(4))),
    ("member", "t", [],
     bits("t.r.\\a.b ", range(3)) + ["t.r.s"] + bits("t.v.\\a.b ", range(3)) + ["t.v.s"]),
]


def normalize(entry):
    return " = ".join(sorted(entry.split(" = ")))


failures = []
for n, (design, prefix, flags, expected) in enumerate(CASES):
    mdir = test.obj_dir + "/" + str(n) + "_" + design
    os.makedirs(mdir, exist_ok=True)
    src = mdir + "/" + design + ".sv"
    test.write_wholefile(src, DESIGNS[design])
    test.run(logfile=mdir + "/vlt_compile.log",
             cmd=["perl", os.environ["VERILATOR_ROOT"] + "/bin/verilator", "--cc"] +
             ([] if design == "tops" else ["--top-module", "t"]) + ["--resiliator", prefix, "-Wno-fatal", "--no-skip-identical", "--Mdir", mdir] +
             flags + [src])
    got = sorted(
        normalize(entry) for entry in re.findall(
            r'R"\((.*?)\)"', test.file_contents(mdir + "/resiliator_flop_names.cpp")))
    want = sorted(normalize(entry) for entry in expected)
    if got != want:
        failures.append(design + " " + prefix + " " + " ".join(flags) + ":\n  got:      " +
                        " ".join(got) + "\n  expected: " + " ".join(want))

if failures:
    test.error("Flip-flop names differ:\n" + "\n".join(failures))

test.passes()
