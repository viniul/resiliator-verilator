// DESCRIPTION: Verilator: Resiliator names a register after the module that writes it
//
// This file ONLY is placed under the Creative Commons Public Domain.
// SPDX-License-Identifier: CC0-1.0

// Output port the child never drives
module undriven(input logic clk, input logic [3:0] d, output logic [3:0] tap);
endmodule
// Output port the child drives
module driven(input logic clk, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) q <= q ^ d;
endmodule
// Undriven output passed through a wrapper
module pass(input logic clk, input logic [3:0] d, output logic [3:0] o);
  undriven u_tap(.clk, .d, .tap(o));
endmodule
// Output driven by a grandchild
module wrap(input logic clk, input logic [3:0] d, output logic [3:0] o);
  driven u_reg(.clk, .d, .q(o));
endmodule
// Drives only the low half of its output
module half(input logic clk, input logic [3:0] d, output logic [3:0] tap);
  always_ff @(posedge clk) tap[1:0] <= tap[1:0] ^ d[1:0];
endmodule
// The only write to the output is in a task nobody calls
module dead(input logic clk, input logic [3:0] d, output logic [3:0] tap);
  task automatic never_called();
    tap = d;
  endtask
endmodule

module t(input logic clk, input logic [3:0] d, output logic [3:0] o0, o1, o2, o3, o4, o5);
  logic [3:0] own_q, drv_q, pass_q, wrap_q, shared_q, half_q, dead_q;
  always_ff @(posedge clk) own_q <= own_q + d;
  undriven u_own(.clk, .d, .tap(own_q));  // t.own_q
  driven u_drv(.clk, .d, .q(drv_q));      // t.u_drv.q
  always_ff @(posedge clk) pass_q <= pass_q - d;
  pass u_pass(.clk, .d, .o(pass_q));      // t.pass_q
  wrap u_wrap(.clk, .d, .o(wrap_q));      // t.u_wrap.u_reg.q
  undriven u_idle(.clk, .d, .tap(shared_q));  // listed before the driver
  driven u_shared(.clk, .d, .q(shared_q));    // t.u_shared.q
  always_ff @(posedge clk) half_q[3:2] <= half_q[3:2] + d[3:2];
  half u_half(.clk, .d, .tap(half_q));    // t.u_half.tap[1:0], t.half_q[3:2]
  always_ff @(posedge clk) dead_q <= dead_q ^ ~d;
  dead u_dead(.clk, .d, .tap(dead_q));    // t.dead_q
  assign o0 = own_q ^ drv_q;
  assign o1 = pass_q;
  assign o2 = wrap_q;
  assign o3 = shared_q;
  assign o4 = half_q;
  assign o5 = dead_q;
endmodule
