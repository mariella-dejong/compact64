* SPDX-License-Identifier: Apache-2.0
* SPDX-FileCopyrightText: 2026 Compact 64 contributors
* Behavioural TPA6138A2 (TI SLOS704B), one channel, inverting, as proposed
* for #9: gain -Rfb/Rin = -1 with Rin = Rfb = 22k, the inverting input a
* virtual ground, output limited to +3.1/-3.05 V. It plays only while Mute
* is above 50 % of VDD (40 to 60 % in the datasheet), UVP above 1.25 V and
* VDD above 3 V; the device's own pop suppression is modelled as a 2 ms
* ramp of the gain. Output through Rout = 33 ohm and Cout = 1 nF (the
* datasheet's ESD filter) to the jack.
*
*   in    the input coupling capacitor's far side (into Rin)
*   mute  Mute pin, uvp  UVP pin, vdd  supply
*   jack  the jack contact (tip or ring)
.subckt tpa in mute uvp vdd jack r=22k
Rin in 0 {r}
Benr enr 0 V = u(V(mute)-0.5*V(vdd))*u(V(uvp)-1.25)*u(V(vdd)-3.0)
Ren enr en 2k
Cen en 0 1u
Bout o 0 V = V(en)*max(min(-V(in), 3.1), -3.05)
Rout o jack 33
Cout jack 0 1n
.ends
