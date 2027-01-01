* SPDX-License-Identifier: Apache-2.0
* SPDX-FileCopyrightText: 2026 Compact 64 contributors
* Behavioural models written from data sheet figures; no vendor model is used.

* AO3401A (AOS rev 3.1): gfs 17 S at 4 A, 47 mOhm typ at -4.5 V, Ciss 645 pF,
* Crss 55 pF at -15 V, about 300 pF near 0 V. vtp: 0.5, 0.9 or 1.3 V.
.model AO3401A VDMOS(pchan Vto={-vtp} Kp=36 Rs=15m Rd={rda} Rg=7.8 Cgs=590p Cgdmax=400p Cgdmin=50p a=0.3 Is=1e-12 N=1.0 Rb=30m Cjo=200p)
.model AO3401B VDMOS(pchan Vto={-vtp2} Kp=36 Rs=15m Rd={rdb} Rg=7.8 Cgs=590p Cgdmax=400p Cgdmin=50p a=0.3 Is=1e-12 N=1.0 Rb=30m Cjo=200p)
* AO3400A: gfs 33 S at 5.7 A, 19 mOhm at 4.5 V, Vth 1.05 V
.model AO3400A VDMOS(nchan Vto=1.05 Kp=60 Rs=5m Rd=8m Rg=3 Cgs=580p Cgdmax=300p Cgdmin=50p a=0.3 Is=1e-12 Rb=30m Cjo=200p)
* SS34 (MDD): 0.34 V at 0.1 A, 0.43 V at 1 A, 0.55 V at 3 A
.model SS34 D(Is=1.6e-5 N=1.5 Rs=30m Cjo=350p)
* M7: about 0.8 V at 0.1 A, 0.9 V at 0.26 A (README, regulator review)
.model M7 D(Is=1e-9 N=1.65 Rs=0.15 Cjo=20p)
* Body diode of an integrated power MOSFET, about 0.75 V at 1 A
.model DBODY D(Is=1e-12 N=1.05 Rs=30m)
.model SWUV SW(vt=3.475 vh=0.475 ron=1 roff=1G)

* LM61440 (TI SNVSBE4C), averaged: no switching ripple.
* VIN start 3.95 V, stop 3.0 V. Soft start 5 ms to 90 %. Output current from 0
* (diode emulation) to the 4.8 A valley limit plus half the ripple. In dropout
* it is a resistor of the high side switch (82 mOhm max) and the inductor.
* The high side switch's body diode carries current from the output back to VIN.
.subckt BUCK vin out pg vset=5 l=15u dcr=54m gm=60 eff=0.9 tfail=1e9 iss=180u
Vone one 0 1
Suv en one vin 0 SWUV
Ren en 0 100k
Cen en 0 100p
* soft start ramp; tEN 0.7 ms counts as 0.126 below zero
Css ss 0 1u
Bfb fb 0 V=V(out)/{vset}
Bss 0 ss I=V(en)>0.5 ? min(min({iss},10m*(1-V(ss))),-0.4*(V(ss)-max(V(fb)+0.08,0.1))) : -20m*(V(ss)+0.126)
Bic ic 0 V=(time<{tfail} ? V(en) : 0)*max(0,min(5,min({gm}*{vset}*(min(V(ss),1)-V(fb))/5,(V(vin)-V(out))/{0.082+dcr})))
Ric ic icf 1k
Cic icf 0 5n
Bout 0 out I=V(icf)
Bin vin 0 I=V(icf)*max(V(out),0)/(max(V(vin),1)*{eff})+(V(vin)>1 ? 1m : 0)
* reverse path: output, inductor, body diode, input
Lr out r1 {l}
Rr r1 r2 {dcr}
Dr r2 vin DBODY
* PGOOD: 94 % falling after 120 us, 95 % rising after 2 ms; needs VIN > 1 V
Bok 0 ok I=(V(en)>0.5 && V(fb)>0.945) ? 0.25u-10u*max(0,V(ok)-1) : -4.2u-10u*min(0,V(ok))
Cok ok 0 1n
Rok ok 0 1G
Bpg pg 0 I=(V(vin)>1 && V(ok)<0.5) ? V(pg)/60 : 0
.ends

* 78xx: 2 V dropout at 0.35 A. The parasitic diode from output to input is real.
.subckt REG78 in out vset=5 ilim=0.7
B1 in out I=max(0,min({ilim},min(20*({vset}-V(out)),(V(in)-V(out)-1.3)/2)))
B2 in 0 I=V(in)>2 ? 5m : V(in)*2.5m
D1 out in DBODY
.ends

* ME6211C33 (Microne V14): 3.3 V, 120 mV at 100 mA, 260 mV at 200 mA, about
* 500 mA, 150 mA into a short. ldo: 3.234 V to 3.366 V.
.subckt ME6211 in out ldo=3.3
B1 in out I=max(0,min(0.15+0.35*min(1,max(0,V(out)/2.5)),min(20*({ldo}-V(out)),(V(in)-V(out))/1.25)))
D1 out in DBODY
.ends
